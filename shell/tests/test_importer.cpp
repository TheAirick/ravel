#include "importer/BookmarkParsers.h"
#include "importer/BrowserProfileDiscovery.h"
#include "importer/ImportPlanner.h"
#include "importer/ImportSafety.h"
#include "importer/ImportTypes.h"
#include "importer/ProfileSnapshot.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>

#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

using namespace Ravel;

namespace {

int g_failures = 0;

void expect(bool cond, QString const& msg)
{
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << "\n";
        ++g_failures;
    }
}

bool writeFile(QString const& path, QByteArray const& data)
{
    QFileInfo const fi(path);
    QDir().mkpath(fi.absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return f.write(data) == data.size() && f.flush();
}

struct FileFingerprint {
    QByteArray sha256;
    qint64 size { -1 };
    qint64 mtimeSec { 0 };
    qint64 mtimeNsec { 0 };
};

FileFingerprint fingerprintFile(QString const& path)
{
    FileFingerprint fp;
    struct stat st {};
    if (::stat(QFile::encodeName(path).constData(), &st) == 0) {
        fp.size = static_cast<qint64>(st.st_size);
        fp.mtimeSec = static_cast<qint64>(st.st_mtim.tv_sec);
        fp.mtimeNsec = static_cast<qint64>(st.st_mtim.tv_nsec);
    }
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        QCryptographicHash h(QCryptographicHash::Sha256);
        h.addData(f.readAll());
        fp.sha256 = h.result();
    }
    return fp;
}

bool fingerprintEqual(FileFingerprint const& a, FileFingerprint const& b)
{
    return a.sha256 == b.sha256 && a.size == b.size
        && a.mtimeSec == b.mtimeSec && a.mtimeNsec == b.mtimeNsec;
}

void testUrlAllowList()
{
    struct Case {
        QString input;
        UrlSanitizeStatus expectedStatus;
        QString expectedUrlContains; // optional substring check when Ok
    };

    QString const overlongUrl = QStringLiteral("https://example.com/") + QString(ImportLimits::kMaxUrlChars, QLatin1Char('a'));

    QVector<Case> const cases = {
        // Valid http/https URLs
        { QStringLiteral("https://example.com/"), UrlSanitizeStatus::Ok, QStringLiteral("https://example.com/") },
        { QStringLiteral("http://example.com/path?a=1&b=2#section"), UrlSanitizeStatus::Ok, QStringLiteral("#section") },
        { QStringLiteral("HTTPS://EXAMPLE.COM/Path#SpaRoute"), UrlSanitizeStatus::Ok, QStringLiteral("https://example.com/Path#SpaRoute") },
        { QStringLiteral("  https://sub.example.org:8443/app  "), UrlSanitizeStatus::Ok, QStringLiteral("https://sub.example.org:8443/app") },
        { QStringLiteral("https://münchen.de/info"), UrlSanitizeStatus::Ok, QStringLiteral("https://") },
        { QStringLiteral("https://[2001:db8::1]:8080/v6"), UrlSanitizeStatus::Ok, QStringLiteral("[2001:db8::1]:8080/v6") },
        { QStringLiteral("http://localhost:3000/dev"), UrlSanitizeStatus::Ok, QStringLiteral("http://localhost:3000/dev") },

        // Every disallowed scheme from §3.2
        { QStringLiteral("javascript:alert(1)"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("JaVaScRiPt:alert(document.cookie)"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("data:text/html,<script>alert(1)</script>"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("file:///etc/passwd"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("blob:https://example.com/1234"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("about:blank"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("about:settings"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("chrome://settings"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("chrome-extension://abcdef/popup.html"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("edge://settings"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("brave://rewards"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("vivaldi://settings"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("moz-extension://1234/page.html"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("place:sort=8&maxResults=10"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("view-source:https://example.com"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("ravel://settings"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("ftp://files.example.com/pub"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("ws://example.com/socket"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("mailto:user@example.com"), UrlSanitizeStatus::Unsafe, {} },

        // Credentialed userinfo
        { QStringLiteral("https://user:pass@x.test/secret"), UrlSanitizeStatus::Credentialed, {} },
        { QStringLiteral("https://user@x.test/account"), UrlSanitizeStatus::Credentialed, {} },
        { QStringLiteral("http://:secret@x.test/"), UrlSanitizeStatus::Credentialed, {} },
        { QStringLiteral("https://@x.test/"), UrlSanitizeStatus::Credentialed, {} },

        // Backslash authority confusion, controls, whitespace, empty host, overlong
        { QStringLiteral("https://evil.test\\@bank.test/"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("https://evil.com\\@bank.com"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("https:\\\\evil.com/test"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("https://example.com/bad\nline"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("https://example.com/has space"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral("https:///missing-host"), UrlSanitizeStatus::Unsafe, {} },
        { QStringLiteral(""), UrlSanitizeStatus::Unsafe, {} },
        { overlongUrl, UrlSanitizeStatus::Unsafe, {} },
    };

    expect(cases.size() >= 30, QStringLiteral("URL allow-list table has >= 30 cases"));
    for (int i = 0; i < cases.size(); ++i) {
        auto const res = sanitizeImportUrl(cases[i].input);
        expect(res.status == cases[i].expectedStatus,
            QStringLiteral("URL case %1 (%2) status mismatch").arg(i).arg(cases[i].input.left(48)));
        if (cases[i].expectedStatus == UrlSanitizeStatus::Ok && !cases[i].expectedUrlContains.isEmpty()) {
            expect(res.url.contains(cases[i].expectedUrlContains),
                QStringLiteral("URL case %1 output '%2' missing '%3'")
                    .arg(i).arg(res.url, cases[i].expectedUrlContains));
        }
    }

    // Dedup key invariants
    expect(importDedupKey(QStringLiteral("https://EXAMPLE.com:443"))
            == importDedupKey(QStringLiteral("https://example.com/")),
        QStringLiteral("dedup normalizes default port 443 and root trailing slash"));
    expect(importDedupKey(QStringLiteral("http://example.com:80/"))
            == importDedupKey(QStringLiteral("http://example.com")),
        QStringLiteral("dedup normalizes default port 80"));
    expect(importDedupKey(QStringLiteral("http://example.com/"))
            != importDedupKey(QStringLiteral("https://example.com/")),
        QStringLiteral("dedup keeps http and https distinct"));
    expect(importDedupKey(QStringLiteral("https://example.com/a"))
            != importDedupKey(QStringLiteral("https://example.com/a/")),
        QStringLiteral("dedup only normalizes trailing slash for root path"));
    expect(importDedupKey(QStringLiteral("https://example.com/app#one"))
            != importDedupKey(QStringLiteral("https://example.com/app#two")),
        QStringLiteral("dedup preserves fragments"));
}

void testTitleSanitizer()
{
    // RLO (U+202E), LRI/PDI (U+2066/U+2069), zero-width (U+200B), C0/C1, BOM, tag chars (U+E0041)
    QString malicious = QStringLiteral("Safe");
    malicious.append(QChar(0x202E)); // RLO
    malicious.append(QStringLiteral("\t\n  "));
    malicious.append(QChar(0x2066)); // LRI
    malicious.append(QStringLiteral("Title"));
    malicious.append(QChar(0x2069)); // PDI
    malicious.append(QChar(0x200B)); // ZWSP
    malicious.append(QChar(0xFEFF)); // BOM
    malicious.append(QChar::highSurrogate(0xE0041));
    malicious.append(QChar::lowSurrogate(0xE0041)); // Unicode tag char
    malicious.append(QChar(0x0007)); // BEL

    QString const cleaned = sanitizeImportTitle(malicious, QStringLiteral("https://example.com"));
    expect(cleaned == QStringLiteral("Safe Title"),
        QStringLiteral("title strips bidi/zwsp/tags/controls, got '%1'").arg(cleaned));

    // Surrogate-safe truncation at 200 code points using 4-byte emoji (U+1F680 rocket)
    QString emojis;
    for (int i = 0; i < 250; ++i) {
        emojis.append(QChar::highSurrogate(0x1F680));
        emojis.append(QChar::lowSurrogate(0x1F680));
    }
    QString const trunc = sanitizeImportTitle(emojis, QStringLiteral("https://example.com"));
    expect(trunc.endsWith(QChar(0x2026)), QStringLiteral("truncated title ends with ellipsis"));
    // Count code points and verify no unpaired surrogates
    int cpCount = 0;
    bool validUtf16 = true;
    for (qsizetype i = 0; i < trunc.size(); ++i) {
        if (trunc.at(i).isHighSurrogate()) {
            if (i + 1 >= trunc.size() || !trunc.at(i + 1).isLowSurrogate())
                validUtf16 = false;
            else
                ++i;
        } else if (trunc.at(i).isLowSurrogate()) {
            validUtf16 = false;
        }
        ++cpCount;
    }
    expect(validUtf16, QStringLiteral("surrogate-safe truncation leaves no unpaired surrogates"));
    expect(cpCount == 200, QStringLiteral("truncated title has exactly 200 code points (got %1)").arg(cpCount));

    // Empty title fallback to display host; empty folder fallback to Untitled Folder
    expect(sanitizeImportTitle(QStringLiteral("   \u200B  "), QStringLiteral("https://docs.example.org/guide"))
            == QStringLiteral("docs.example.org"),
        QStringLiteral("empty title falls back to display host"));
    expect(sanitizeFolderName(QStringLiteral("  \t ")) == QStringLiteral("Untitled Folder"),
        QStringLiteral("empty folder name falls back to Untitled Folder"));
}

void testChromiumJsonAndFifoAndOversize()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    // Build nested folder tree reaching depth 17 (root children = depth 1, depth 17 must be skipped)
    QJsonObject deepObj {
        { QStringLiteral("type"), QStringLiteral("url") },
        { QStringLiteral("name"), QStringLiteral("TooDeepLeaf") },
        { QStringLiteral("url"), QStringLiteral("https://deep.example.com/17") },
    };
    QJsonObject cur = deepObj;
    for (int d = 16; d >= 1; --d) {
        QJsonObject folder {
            { QStringLiteral("type"), QStringLiteral("folder") },
            { QStringLiteral("name"), QStringLiteral("D%1").arg(d) },
            { QStringLiteral("children"), QJsonArray { cur } },
        };
        cur = folder;
    }

    QJsonObject rootDoc {
        { QStringLiteral("version"), 1 },
        { QStringLiteral("roots"), QJsonObject {
              { QStringLiteral("bookmark_bar"), QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("folder") },
                    { QStringLiteral("children"), QJsonArray {
                          QJsonObject {
                              { QStringLiteral("type"), QStringLiteral("url") },
                              { QStringLiteral("name"), QStringLiteral("BarItem") },
                              { QStringLiteral("url"), QStringLiteral("https://bar.example.com/") },
                          },
                          cur,
                      } },
                } },
              { QStringLiteral("other"), QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("folder") },
                    { QStringLiteral("children"), QJsonArray {
                          QJsonObject {
                              { QStringLiteral("type"), QStringLiteral("url") },
                              { QStringLiteral("name"), QStringLiteral("OtherItem") },
                              { QStringLiteral("url"), QStringLiteral("https://other.example.com/") },
                          },
                      } },
                } },
              { QStringLiteral("synced"), QJsonObject {
                    { QStringLiteral("type"), QStringLiteral("folder") },
                    { QStringLiteral("children"), QJsonArray {
                          QJsonObject {
                              { QStringLiteral("type"), QStringLiteral("url") },
                              { QStringLiteral("name"), QStringLiteral("MobileItem") },
                              { QStringLiteral("url"), QStringLiteral("https://mobile.example.com/") },
                          },
                      } },
                } },
          } },
    };

    QString const bmPath = tmp.filePath(QStringLiteral("Bookmarks"));
    writeFile(bmPath, QJsonDocument(rootDoc).toJson(QJsonDocument::Compact));

    QString const prefsPath = tmp.filePath(QStringLiteral("Preferences"));
    writeFile(prefsPath,
        R"JSON({"pinned_tabs":[{"url":"https://pinned.example.com/"},{"url":"javascript:alert(1)"}],"other_secret":"ignored"})JSON");

    ImportProfile prof;
    prof.sourceId = QStringLiteral("chromium:test:Default");
    prof.browserId = QStringLiteral("chromium");
    prof.browserName = QStringLiteral("Chromium");
    prof.profileName = QStringLiteral("Default profile");
    prof.kind = ImportProfileKind::Chromium;
    prof.bookmarksPath = bmPath;
    prof.preferencesPath = prefsPath;

    ImportTree const tree = parseChromiumBookmarks(prof);
    expect(tree.error.isEmpty(), QStringLiteral("valid Chromium JSON parses without error"));
    expect(tree.counts.skippedTooDeep == 1,
        QStringLiteral("depth 17 leaf skipped (got %1)").arg(tree.counts.skippedTooDeep));
    expect(tree.counts.skippedUnsafe == 1,
        QStringLiteral("unsafe pinned_tabs URL counted (got %1)").arg(tree.counts.skippedUnsafe));
    expect(tree.pinnedTabUrls.size() == 1 && tree.pinnedTabUrls.first() == QStringLiteral("https://pinned.example.com/"),
        QStringLiteral("valid pinned_tabs URL extracted"));
    expect(tree.other.children.size() == 1, QStringLiteral("other root parsed"));
    expect(tree.mobile.children.size() == 1, QStringLiteral("synced/mobile root parsed"));

    // Malformed JSON
    QString const badPath = tmp.filePath(QStringLiteral("BadBookmarks"));
    writeFile(badPath, "{not json");
    ImportProfile badProf = prof;
    badProf.bookmarksPath = badPath;
    badProf.preferencesPath.clear();
    ImportTree const badTree = parseChromiumBookmarks(badProf);
    expect(badTree.error == QStringLiteral("This profile uses a format Ravel doesn't understand yet."),
        QStringLiteral("malformed JSON produces exact plain error (got '%1')").arg(badTree.error));

    // 33 MiB file refused
    QString const bigPath = tmp.filePath(QStringLiteral("BigBookmarks"));
    {
        QFile f(bigPath);
        expect(f.open(QIODevice::WriteOnly), QStringLiteral("open big file"));
        expect(f.resize(33LL * 1024 * 1024), QStringLiteral("resize big file to 33 MiB"));
    }
    ImportProfile bigProf = prof;
    bigProf.bookmarksPath = bigPath;
    bigProf.preferencesPath.clear();
    ImportTree const bigTree = parseChromiumBookmarks(bigProf);
    expect(bigTree.error == QStringLiteral("This bookmarks file is too large (over 32 MB)."),
        QStringLiteral("33 MiB JSON refused with exact copy (got '%1')").arg(bigTree.error));

    // FIFO refused & symlink to FIFO refused (must never hang!)
    QString const fifoPath = tmp.filePath(QStringLiteral("fifo-bookmarks"));
    expect(::mkfifo(QFile::encodeName(fifoPath).constData(), 0600) == 0, QStringLiteral("mkfifo succeeded"));
    ImportProfile fifoProf = prof;
    fifoProf.bookmarksPath = fifoPath;
    fifoProf.preferencesPath.clear();
    ImportTree const fifoTree = parseChromiumBookmarks(fifoProf);
    expect(!fifoTree.error.isEmpty(), QStringLiteral("FIFO refused without blocking"));

    QString const fifoLink = tmp.filePath(QStringLiteral("fifo-symlink"));
    expect(::symlink(QFile::encodeName(fifoPath).constData(), QFile::encodeName(fifoLink).constData()) == 0,
        QStringLiteral("symlink to FIFO created"));
    fifoProf.bookmarksPath = fifoLink;
    ImportTree const linkTree = parseChromiumBookmarks(fifoProf);
    expect(!linkTree.error.isEmpty(), QStringLiteral("symlink to FIFO refused without blocking"));
}

void createSyntheticFirefoxDb(QString const& dbPath, bool enableWal, bool includeMaliciousSchema = false)
{
    QString const conn = QStringLiteral("test-ff-builder-%1").arg(qHash(dbPath));
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
        db.setDatabaseName(dbPath);
        expect(db.open(), QStringLiteral("open synthetic Firefox DB for creation"));
        QSqlQuery q(db);
        if (enableWal)
            expect(q.exec(QStringLiteral("PRAGMA journal_mode=WAL")), QStringLiteral("set WAL mode"));
        if (includeMaliciousSchema) {
            expect(q.exec(QStringLiteral("CREATE TABLE unrelated(x INT)")), QStringLiteral("create bad schema"));
        } else {
            expect(q.exec(QStringLiteral(
                       "CREATE TABLE moz_places (id INTEGER PRIMARY KEY, url TEXT, title TEXT)")),
                QStringLiteral("create moz_places"));
            expect(q.exec(QStringLiteral(
                       "CREATE TABLE moz_bookmarks ("
                       "id INTEGER PRIMARY KEY, type INTEGER, fk INTEGER, parent INTEGER, "
                       "position INTEGER, title TEXT, guid TEXT)")),
                QStringLiteral("create moz_bookmarks"));

            // Roots
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (1, 2, NULL, 0, 0, '', 'root________')"));
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (2, 2, NULL, 1, 0, 'Menu', 'menu________')"));
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (3, 2, NULL, 1, 1, 'Toolbar', 'toolbar_____')"));
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (4, 2, NULL, 1, 2, 'Tags', 'tags________')"));
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (5, 2, NULL, 1, 3, 'Other', 'unfiled_____')"));
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (6, 2, NULL, 1, 4, 'Mobile', 'mobile______')"));

            // Places
            q.exec(QStringLiteral("INSERT INTO moz_places VALUES (10, 'https://ff-toolbar.example.com/', 'Fallback Place Title')"));
            q.exec(QStringLiteral("INSERT INTO moz_places VALUES (11, 'https://ff-menu.example.com/', 'Menu Place')"));
            q.exec(QStringLiteral("INSERT INTO moz_places VALUES (12, 'https://ff-tagged.example.com/', 'Tagged Should Be Excluded')"));
            q.exec(QStringLiteral("INSERT INTO moz_places VALUES (13, 'https://ff-other.example.com/', 'Other Place')"));

            // Bookmarks: empty b.title falls back to p.title; type=3 separator skipped; tags subtree excluded
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (100, 1, 10, 3, 0, '', 'bm1_________')"));
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (101, 3, NULL, 3, 1, NULL, 'sep1________')"));
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (102, 1, 11, 2, 0, 'Explicit Menu Title', 'bm2_________')"));
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (103, 2, NULL, 4, 0, 'mytag', 'tagf________')"));
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (104, 1, 12, 103, 0, 'InTag', 'bm3_________')"));
            q.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (105, 1, 13, 5, 0, 'Other BM', 'bm4_________')"));
        }
        db.close();
    }
    QSqlDatabase::removeDatabase(conn);
}

void testDiscoveryContainmentAndPrivacy()
{
    QTemporaryDir sandbox;
    expect(sandbox.isValid(), QStringLiteral("sandbox dir valid"));
    QTemporaryDir outsideDir;
    expect(outsideDir.isValid(), QStringLiteral("outside dir valid"));

    QString const home = sandbox.filePath(QStringLiteral("home"));
    QString const cfg = sandbox.filePath(QStringLiteral("config"));
    QString const cache = sandbox.filePath(QStringLiteral("cache"));
    QDir().mkpath(home);
    QDir().mkpath(cfg);
    QDir().mkpath(cache);

    // Chromium with Local State containing gaia_name/user_name (must NEVER leak) + decoy sensitive files
    QString const chromRoot = cfg + QStringLiteral("/chromium");
    writeFile(chromRoot + QStringLiteral("/Local State"),
        R"({"os_crypt":{"encrypted_key":"SECRET_KEY"},"profile":{"info_cache":{)"
        R"("Default":{"name":"Personal","gaia_name":"LEAK_GAIA_NAME","user_name":"leak@example.com","hosted_domain":"secret.corp"},)"
        R"("Profile 1":{"name":"Work","gaia_given_name":"LEAK_GIVEN"},)"
        R"("Guest Profile":{"name":"Guest"}}}})");
    writeFile(chromRoot + QStringLiteral("/Default/Bookmarks"), R"({"roots":{"bookmark_bar":{"children":[]}}})");
    writeFile(chromRoot + QStringLiteral("/Profile 1/Bookmarks"), R"({"roots":{"bookmark_bar":{"children":[]}}})");
    writeFile(chromRoot + QStringLiteral("/Guest Profile/Bookmarks"), R"({"roots":{"bookmark_bar":{"children":[]}}})");
    // Decoy sensitive files that MUST NEVER be opened
    writeFile(chromRoot + QStringLiteral("/Default/Login Data"), "decoy");
    writeFile(chromRoot + QStringLiteral("/Default/Cookies"), "decoy");
    writeFile(chromRoot + QStringLiteral("/Default/History"), "decoy");
    writeFile(chromRoot + QStringLiteral("/Default/Web Data"), "decoy");

    // Firefox profiles.ini with: relative profile, absolute inside-root profile, '..' escape, outside-root absolute
    QString const ffRoot = home + QStringLiteral("/.mozilla/firefox");
    QString const ffRelProf = ffRoot + QStringLiteral("/abcd1234.default-release");
    QString const ffAbsInsideProf = sandbox.filePath(QStringLiteral("alt-ff-profile"));
    QString const ffOutsideProf = outsideDir.filePath(QStringLiteral("escaped-profile"));
    QDir().mkpath(ffRelProf);
    QDir().mkpath(ffAbsInsideProf);
    QDir().mkpath(ffOutsideProf);
    createSyntheticFirefoxDb(ffRelProf + QStringLiteral("/places.sqlite"), false);
    createSyntheticFirefoxDb(ffAbsInsideProf + QStringLiteral("/places.sqlite"), false);
    createSyntheticFirefoxDb(ffOutsideProf + QStringLiteral("/places.sqlite"), false);
    // Decoy Firefox sensitive files
    writeFile(ffRelProf + QStringLiteral("/logins.json"), "decoy");
    writeFile(ffRelProf + QStringLiteral("/key4.db"), "decoy");
    writeFile(ffRelProf + QStringLiteral("/cookies.sqlite"), "decoy");
    writeFile(ffRelProf + QStringLiteral("/formhistory.sqlite"), "decoy");
    writeFile(ffRelProf + QStringLiteral("/sessionstore.jsonlz4"), "decoy");

    QString const iniContent = QStringLiteral(
        "[Install12345]\n"
        "Default=abcd1234.default-release\n\n"
        "[Profile0]\n"
        "Name=Release\n"
        "IsRelative=1\n"
        "Path=abcd1234.default-release\n"
        "Default=0\n\n"
        "[Profile1]\n"
        "Name=CustomAbs\n"
        "IsRelative=0\n"
        "Path=%1\n"
        "Default=1\n\n"
        "[Profile2]\n"
        "Name=DotDotEscape\n"
        "IsRelative=1\n"
        "Path=../../outside\n\n"
        "[Profile3]\n"
        "Name=OutsideRoot\n"
        "IsRelative=0\n"
        "Path=%2\n")
                                   .arg(ffAbsInsideProf, ffOutsideProf);
    writeFile(ffRoot + QStringLiteral("/profiles.ini"), iniContent.toUtf8());

    ImportEnv env;
    env.home = home;
    env.configHome = cfg;
    env.cacheHome = cache;
    env.root = sandbox.path();

    QStringList probedPaths;
    auto hook = [&](QString const& p) { probedPaths.append(p); };

    QVector<ImportProfile> const profiles = BrowserProfileDiscovery::discoverProfiles(env, {}, hook);

    // Serialize every field of discovered profiles and assert no leaked identity strings
    QString serialized;
    int chromCount = 0;
    int ffCount = 0;
    bool ffInstallDefaultCorrect = false;
    for (ImportProfile const& p : profiles) {
        serialized += p.sourceId + p.browserId + p.browserName + p.profileDirName + p.profileName + p.packaging + p.bookmarksPath;
        if (p.browserId == QStringLiteral("chromium")) {
            ++chromCount;
            expect(p.profileDirName != QStringLiteral("Guest Profile"), QStringLiteral("Guest Profile skipped"));
        }
        if (p.browserId == QStringLiteral("firefox")) {
            ++ffCount;
            expect(p.profileName != QStringLiteral("DotDotEscape"), QStringLiteral(".. escape rejected"));
            expect(p.profileName != QStringLiteral("OutsideRoot"), QStringLiteral("outside containment root rejected"));
            if (p.profileName == QStringLiteral("Release") && p.isDefault)
                ffInstallDefaultCorrect = true;
            if (p.profileName == QStringLiteral("CustomAbs"))
                expect(!p.isDefault, QStringLiteral("Install default overrides Profile1 Default=1"));
        }
    }
    expect(chromCount == 2, QStringLiteral("found 2 Chromium profiles (Default + Profile 1), got %1").arg(chromCount));
    expect(ffCount == 2, QStringLiteral("found 2 valid Firefox profiles, got %1").arg(ffCount));
    expect(ffInstallDefaultCorrect, QStringLiteral("[Install] Default= won over [Profile1] Default=1"));
    expect(!serialized.contains(QStringLiteral("LEAK_GAIA_NAME"))
            && !serialized.contains(QStringLiteral("leak@example.com"))
            && !serialized.contains(QStringLiteral("LEAK_GIVEN"))
            && !serialized.contains(QStringLiteral("SECRET_KEY")),
        QStringLiteral("no gaia_name/user_name/os_crypt leaked into output structs"));

    // Assert containment and sensitive-file allow-list on every probed path
    QString const canonSandbox = QFileInfo(sandbox.path()).canonicalFilePath();
    QStringList const forbiddenFiles = {
        QStringLiteral("Login Data"), QStringLiteral("Cookies"), QStringLiteral("History"),
        QStringLiteral("Web Data"), QStringLiteral("logins.json"), QStringLiteral("key4.db"),
        QStringLiteral("cookies.sqlite"), QStringLiteral("formhistory.sqlite"), QStringLiteral("sessionstore.jsonlz4"),
    };
    for (QString const& p : probedPaths) {
        expect(p.startsWith(canonSandbox + QLatin1Char('/')) || p == canonSandbox,
            QStringLiteral("probed path '%1' stays inside sandbox '%2'").arg(p, canonSandbox));
        QString const base = QFileInfo(p).fileName();
        expect(!forbiddenFiles.contains(base),
            QStringLiteral("forbidden sensitive file '%1' was never probed").arg(base));
    }
}

void testFirefoxParserAndSnapshot()
{
    expect(QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE")),
        QStringLiteral("QSQLITE driver available"));

    QTemporaryDir sandbox;
    expect(sandbox.isValid(), QStringLiteral("sandbox valid"));
    QString const profDir = sandbox.filePath(QStringLiteral("ff-prof"));
    QString const cacheDir = sandbox.filePath(QStringLiteral("cache"));
    QDir().mkpath(profDir);
    QDir().mkpath(cacheDir);

    QString const dbPath = profDir + QStringLiteral("/places.sqlite");
    createSyntheticFirefoxDb(dbPath, /*enableWal=*/true);

    // Keep an exclusive writer holding an open WAL transaction with uncheckpointed rows!
    QString const lockConn = QStringLiteral("test-ff-exclusive-lock");
    {
        QSqlDatabase lockDb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), lockConn);
        lockDb.setDatabaseName(dbPath);
        expect(lockDb.open(), QStringLiteral("open locking connection"));
        QSqlQuery lq(lockDb);
        expect(lq.exec(QStringLiteral("PRAGMA wal_autocheckpoint=0")), QStringLiteral("disable autocheckpoint"));
        expect(lq.exec(QStringLiteral("PRAGMA locking_mode=EXCLUSIVE")), QStringLiteral("set exclusive locking"));
        expect(lq.exec(QStringLiteral("BEGIN IMMEDIATE")), QStringLiteral("begin WAL write tx"));
        expect(lq.exec(QStringLiteral("INSERT INTO moz_places VALUES (20, 'https://wal-only.example.com/', 'WAL Only Title')")),
            QStringLiteral("insert WAL place"));
        expect(lq.exec(QStringLiteral("INSERT INTO moz_bookmarks VALUES (200, 1, 20, 3, 2, 'WAL Bookmark', 'bmwal_______')")),
            QStringLiteral("insert WAL bookmark"));
        expect(lq.exec(QStringLiteral("COMMIT")), QStringLiteral("commit to WAL (uncheckpointed)"));
        // Hold another open write transaction so the DB stays exclusively locked while we snapshot!
        expect(lq.exec(QStringLiteral("BEGIN IMMEDIATE")), QStringLiteral("hold open exclusive write tx"));

        // Note: SQLite itself creates -wal/-shm for the writer; record directory listing & fingerprints now.
        QStringList const dirBefore = QDir(profDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name);
        FileFingerprint const mainBefore = fingerprintFile(dbPath);
        FileFingerprint const walBefore = fingerprintFile(dbPath + QStringLiteral("-wal"));

        ImportEnv env;
        env.home = sandbox.path();
        env.configHome = sandbox.filePath(QStringLiteral("config"));
        env.cacheHome = cacheDir;
        env.root = sandbox.path();

        ImportProfile prof;
        prof.sourceId = QStringLiteral("firefox:test:prof");
        prof.browserId = QStringLiteral("firefox");
        prof.browserName = QStringLiteral("Firefox");
        prof.profileName = QStringLiteral("Release");
        prof.kind = ImportProfileKind::Firefox;
        prof.profilePath = profDir;
        prof.bookmarksPath = dbPath;

        ImportTree const tree = parseFirefoxPlaces(prof, env);
        expect(tree.error.isEmpty(), QStringLiteral("locked WAL Firefox DB parsed cleanly (err='%1')").arg(tree.error));

        // Verify fallback title, separator skipped, tags excluded, AND WAL-only row present!
        bool sawFallbackTitle = false;
        bool sawWalRow = false;
        for (ImportNode const& n : tree.toolbar.children) {
            if (n.url == QStringLiteral("https://ff-toolbar.example.com/")
                && n.title == QStringLiteral("Fallback Place Title")) {
                sawFallbackTitle = true;
            }
            if (n.url == QStringLiteral("https://wal-only.example.com/")
                && n.title == QStringLiteral("WAL Bookmark")) {
                sawWalRow = true;
            }
        }
        expect(sawFallbackTitle, QStringLiteral("Firefox empty b.title fell back to moz_places.title"));
        expect(sawWalRow, QStringLiteral("Firefox uncheckpointed WAL bookmark read while locked"));
        expect(tree.toolbar.children.size() == 2,
            QStringLiteral("separator skipped, toolbar has 2 bookmarks (got %1)").arg(tree.toolbar.children.size()));
        expect(tree.menu.children.size() == 1 && tree.menu.children.first().title == QStringLiteral("Explicit Menu Title"),
            QStringLiteral("Firefox menu parsed"));
        expect(tree.other.children.size() == 1, QStringLiteral("Firefox unfiled parsed"));

        // Verify tags root completely excluded
        ImportPlan const plan = buildImportPlan(tree);
        bool sawTagged = false;
        for (ImportPlanItem const& item : plan.items) {
            if (item.url.contains(QStringLiteral("ff-tagged")))
                sawTagged = true;
        }
        expect(!sawTagged, QStringLiteral("tags________ subtree excluded"));

        // Verify source files & directory listing untouched
        QStringList const dirAfter = QDir(profDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name);
        FileFingerprint const mainAfter = fingerprintFile(dbPath);
        FileFingerprint const walAfter = fingerprintFile(dbPath + QStringLiteral("-wal"));
        expect(dirBefore == dirAfter, QStringLiteral("Firefox source dir listing unchanged"));
        expect(fingerprintEqual(mainBefore, mainAfter), QStringLiteral("places.sqlite sha256/size/mtime unchanged"));
        expect(fingerprintEqual(walBefore, walAfter), QStringLiteral("places.sqlite-wal sha256/size/mtime unchanged"));

        lq.exec(QStringLiteral("ROLLBACK"));
        lockDb.close();
    }
    QSqlDatabase::removeDatabase(lockConn);

    // Non-WAL source DB: assert NO -shm or -journal created next to source!
    QString const cleanProfDir = sandbox.filePath(QStringLiteral("ff-clean"));
    QDir().mkpath(cleanProfDir);
    QString const cleanDbPath = cleanProfDir + QStringLiteral("/places.sqlite");
    createSyntheticFirefoxDb(cleanDbPath, /*enableWal=*/false);
    QStringList const cleanDirBefore = QDir(cleanProfDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name);
    FileFingerprint const cleanFpBefore = fingerprintFile(cleanDbPath);
    ImportEnv env;
    env.home = sandbox.path();
    env.cacheHome = cacheDir;
    env.root = sandbox.path();
    ImportProfile cleanProf;
    cleanProf.profilePath = cleanProfDir;
    cleanProf.bookmarksPath = cleanDbPath;
    cleanProf.kind = ImportProfileKind::Firefox;
    ImportTree const cleanTree = parseFirefoxPlaces(cleanProf, env);
    expect(cleanTree.error.isEmpty(), QStringLiteral("clean Firefox DB parsed"));
    QStringList const cleanDirAfter = QDir(cleanProfDir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name);
    expect(cleanDirBefore == cleanDirAfter, QStringLiteral("no -shm/-journal created next to source"));
    expect(fingerprintEqual(cleanFpBefore, fingerprintFile(cleanDbPath)), QStringLiteral("clean source untouched"));

    // Schema mismatch error message (unrelated table)
    QString const badProfDir = sandbox.filePath(QStringLiteral("ff-bad-schema"));
    QDir().mkpath(badProfDir);
    createSyntheticFirefoxDb(badProfDir + QStringLiteral("/places.sqlite"), false, /*includeMaliciousSchema=*/true);
    ImportProfile badProf = cleanProf;
    badProf.profilePath = badProfDir;
    badProf.bookmarksPath = badProfDir + QStringLiteral("/places.sqlite");
    ImportTree const badSchemaTree = parseFirefoxPlaces(badProf, env);
    expect(badSchemaTree.error == QStringLiteral("This profile uses a format Ravel doesn't understand yet."),
        QStringLiteral("schema mismatch produces exact error (got '%1')").arg(badSchemaTree.error));

    // View-spoof & trusted_schema=OFF check: moz_bookmarks as VIEW must be rejected by type='table' probe,
    // and sqlite_master/PRAGMA trusted_schema=OFF blocks untrusted views/expressions.
    QString const viewProfDir = sandbox.filePath(QStringLiteral("ff-view-spoof"));
    QDir().mkpath(viewProfDir);
    QString const viewDbPath = viewProfDir + QStringLiteral("/places.sqlite");
    {
        QString const vConn = QStringLiteral("test-ff-view-spoof");
        {
            QSqlDatabase vdb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), vConn);
            vdb.setDatabaseName(viewDbPath);
            expect(vdb.open(), QStringLiteral("open view-spoof DB"));
            QSqlQuery vq(vdb);
            vq.exec(QStringLiteral("CREATE TABLE moz_places (id INTEGER PRIMARY KEY, url TEXT, title TEXT)"));
            vq.exec(QStringLiteral(
                "CREATE VIEW moz_bookmarks AS SELECT 1 AS id, 1 AS type, 1 AS fk, 0 AS parent, "
                "0 AS position, 'spoof' AS title, 'toolbar_____' AS guid"));
            vdb.close();
        }
        QSqlDatabase::removeDatabase(vConn);
    }
    ImportProfile viewProf = cleanProf;
    viewProf.profilePath = viewProfDir;
    viewProf.bookmarksPath = viewDbPath;
    ImportTree const viewTree = parseFirefoxPlaces(viewProf, env);
    expect(viewTree.error == QStringLiteral("This profile uses a format Ravel doesn't understand yet."),
        QStringLiteral("VIEW masquerading as moz_bookmarks rejected (got '%1')").arg(viewTree.error));

    // Free-space refusal
    FirefoxSnapshot const lowSpace = snapshotFirefoxPlaces(cleanProfDir, env, {}, QDeadlineTimer(5000), /*availableSpaceOverride=*/16);
    expect(!lowSpace.isValid()
            && lowSpace.error == QStringLiteral("Not enough free disk space to read this profile safely."),
        QStringLiteral("free-space check refuses snapshot cleanly"));

    // Cancel mid-copy leaves no files behind
    CancelToken tok = makeCancelToken();
    tok->store(true);
    QString const cancelledDst = sandbox.filePath(QStringLiteral("should-not-exist.sqlite"));
    CopyFileStatus const cancelStatus = copyRegularFileBounded(
        cleanDbPath, cancelledDst, ImportLimits::kMaxPlacesBytes, tok, QDeadlineTimer(5000));
    expect(cancelStatus == CopyFileStatus::Cancelled && !QFileInfo::exists(cancelledDst),
        QStringLiteral("cancelled copy leaves no destination file"));
}

void testNetscapeHtmlParser()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    QString const htmlPath = tmp.filePath(QStringLiteral("bookmarks.html"));
    QByteArray const html =
        "<!DOCTYPE NETSCAPE-Bookmark-file-1>\n"
        "<META HTTP-EQUIV=\"Content-Type\" CONTENT=\"text/html; charset=UTF-8\">\n"
        "<TITLE>Bookmarks</TITLE>\n"
        "<DL><p>\n"
        "  <DT><H3 PERSONAL_TOOLBAR_FOLDER=\"true\">Bookmarks Bar</H3>\n"
        "  <DL><p>\n"
        "    <DT><A HREF=\"https://bar.example.com/a?x=1&amp;y=2\" ICON=\"data:image/png;base64,AAAA\">Bar &amp; Grill &#x2605;</A>\n"
        "    <DT><A HREF=\"javascript&#58;alert(1)\">XSS Entity</A>\n"
        "    <DT><H3>Nested</H3>\n"
        "    <DL><p>\n"
        "      <DT><A HREF=\"https://nested.example.com/\">Nested Link</A>\n"
        "    </DL><p>\n"
        "  </DL><p>\n"
        "  <DT><A HREF=\"https://loose-other.example.com/\">Loose Other</A>\n"
        "  <DT><H3>Unclosed Folder</H3>\n"
        "  <DL><p>\n"
        "    <DT><A HREF=\"https://unclosed.example.com/\">Unclosed Link</A>\n"; // deliberately unclosed <DL>

    writeFile(htmlPath, html);
    ImportTree const tree = parseNetscapeHtml(htmlPath);
    expect(tree.error.isEmpty(), QStringLiteral("Netscape HTML parsed cleanly"));
    expect(tree.counts.skippedUnsafe == 1,
        QStringLiteral("entity-encoded javascript&#58; rejected (got %1)").arg(tree.counts.skippedUnsafe));
    expect(tree.toolbar.children.size() == 2,
        QStringLiteral("toolbar has 1 bookmark + 1 folder (got %1)").arg(tree.toolbar.children.size()));
    if (!tree.toolbar.children.isEmpty()) {
        expect(tree.toolbar.children[0].url == QStringLiteral("https://bar.example.com/a?x=1&y=2"),
            QStringLiteral("HTML entities decoded in HREF"));
        expect(tree.toolbar.children[0].title == QStringLiteral("Bar & Grill \u2605"),
            QStringLiteral("HTML entities decoded in title (got '%1')").arg(tree.toolbar.children[0].title));
    }
    expect(tree.other.children.size() == 2,
        QStringLiteral("other has loose link + unclosed folder (got %1)").arg(tree.other.children.size()));

    // Unclosed <A> must stop at the next <DT>, <A>, or <DL> so subsequent bookmarks are never swallowed
    QString const unclosedAPath = tmp.filePath(QStringLiteral("unclosed-a.html"));
    writeFile(unclosedAPath,
        "<!DOCTYPE NETSCAPE-Bookmark-file-1><DL><p>"
        "<DT><A HREF=\"https://first-unclosed.test/\">unclosed "
        "<DT><A HREF=\"https://after.test/\">after</DL>");
    ImportTree const unclosedTree = parseNetscapeHtml(unclosedAPath);
    expect(unclosedTree.error.isEmpty(), QStringLiteral("unclosed <A> HTML parsed without error"));
    expect(unclosedTree.other.children.size() == 2,
        QStringLiteral("unclosed <A> does not swallow subsequent bookmark (got %1)").arg(unclosedTree.other.children.size()));
    if (unclosedTree.other.children.size() == 2) {
        expect(unclosedTree.other.children[0].url == QStringLiteral("https://first-unclosed.test/")
                && unclosedTree.other.children[0].title == QStringLiteral("unclosed"),
            QStringLiteral("first unclosed <A> bookmark preserved (title='%1')").arg(unclosedTree.other.children[0].title));
        expect(unclosedTree.other.children[1].url == QStringLiteral("https://after.test/")
                && unclosedTree.other.children[1].title == QStringLiteral("after"),
            QStringLiteral("bookmark after unclosed <A> preserved (title='%1')").arg(unclosedTree.other.children[1].title));
    }
}

void testPlannerFlatteningCapsAndPruning()
{
    // 1. Depth flattening "G / H / I" under F + empty folder pruning
    ImportTree tree;
    ImportNode leaf { ImportNode::Kind::Bookmark, QStringLiteral("Deep"), QStringLiteral("https://deep.test/"), {} };
    ImportNode folderI { ImportNode::Kind::Folder, QStringLiteral("I"), {}, { leaf } };
    ImportNode folderH { ImportNode::Kind::Folder, QStringLiteral("H"), {}, { folderI } };
    ImportNode folderG { ImportNode::Kind::Folder, QStringLiteral("G"), {}, { folderH } };
    ImportNode emptyFolder { ImportNode::Kind::Folder, QStringLiteral("Empty"), {}, {} };
    ImportNode folderF { ImportNode::Kind::Folder, QStringLiteral("F"), {}, { folderG, emptyFolder } };
    tree.toolbar.children.append(folderF);
    tree.toolbar.children.append(emptyFolder);

    ImportPlan const flatPlan = buildImportPlan(tree);
    expect(flatPlan.folders.size() == 2,
        QStringLiteral("flattened plan has 2 folders (F and 'G / H / I'), got %1").arg(flatPlan.folders.size()));
    if (flatPlan.folders.size() == 2) {
        expect(flatPlan.folders[0].name == QStringLiteral("F") && flatPlan.folders[0].parentKey.isEmpty(),
            QStringLiteral("top folder is F"));
        expect(flatPlan.folders[1].name == QStringLiteral("G / H / I")
                && flatPlan.folders[1].parentKey == flatPlan.folders[0].key,
            QStringLiteral("deep folder flattened to 'G / H / I' under F (got '%1')").arg(flatPlan.folders[1].name));
    }

    // 2. Folder cap 200
    ImportTree manyFoldersTree;
    for (int i = 0; i < 250; ++i) {
        ImportNode bm { ImportNode::Kind::Bookmark, QStringLiteral("BM %1").arg(i),
            QStringLiteral("https://f%1.example.com/").arg(i), {} };
        ImportNode f { ImportNode::Kind::Folder, QStringLiteral("Folder %1").arg(i), {}, { bm } };
        manyFoldersTree.toolbar.children.append(f);
    }
    ImportPlan const cappedFolderPlan = buildImportPlan(manyFoldersTree);
    expect(cappedFolderPlan.folders.size() == ImportLimits::kMaxImportedFolders,
        QStringLiteral("folder cap enforced at 200 (got %1)").arg(cappedFolderPlan.folders.size()));
    expect(cappedFolderPlan.items.size() == 250,
        QStringLiteral("items beyond folder cap flatten to ancestor and are still kept (got %1)").arg(cappedFolderPlan.items.size()));

    // 3. Item cap 2,000
    ImportTree manyItemsTree;
    for (int i = 0; i < 2500; ++i) {
        manyItemsTree.toolbar.children.append(ImportNode {
            ImportNode::Kind::Bookmark,
            QStringLiteral("Item %1").arg(i),
            QStringLiteral("https://item.example.com/%1").arg(i),
            {},
        });
    }
    ImportPlan const cappedItemPlan = buildImportPlan(manyItemsTree);
    expect(cappedItemPlan.items.size() == ImportLimits::kMaxImportedItems,
        QStringLiteral("item cap enforced at 2,000 (got %1)").arg(cappedItemPlan.items.size()));
    expect(cappedItemPlan.counts.skippedOverLimit == 500,
        QStringLiteral("skippedOverLimit == 500 (got %1)").arg(cappedItemPlan.counts.skippedOverLimit));
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    testUrlAllowList();
    testTitleSanitizer();
    testChromiumJsonAndFifoAndOversize();
    testDiscoveryContainmentAndPrivacy();
    testFirefoxParserAndSnapshot();
    testNetscapeHtmlParser();
    testPlannerFlatteningCapsAndPruning();

    if (g_failures > 0) {
        std::cerr << "ravel-importer-tests FAILED (" << g_failures << " failure(s))\n";
        return 1;
    }
    std::cout << "ravel-importer-tests OK\n";
    return 0;
}
