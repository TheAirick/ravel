#include "model/SessionCookiesStore.h"
#include "model/SessionStore.h"

#include <AK/Time.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebView/CookieJar.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>

#include <iostream>
#include <sys/stat.h>

using Ravel::SessionCookieRecord;
using Ravel::SessionCookiesStore;
using Ravel::SessionStore;

namespace {

int g_checks = 0;
int g_failures = 0;

void expect(bool cond, QString const& msg)
{
    ++g_checks;
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << "\n";
        ++g_failures;
    }
}

HTTP::Cookie::Cookie make_cookie(
    char const* name,
    char const* value,
    char const* domain,
    char const* path,
    bool persistent,
    qint64 creationMs,
    qint64 lastAccessMs,
    qint64 expiryMs,
    bool secure = false,
    bool httpOnly = false,
    bool hostOnly = true,
    HTTP::Cookie::SameSite sameSite = HTTP::Cookie::SameSite::Default,
    char const* partitionKey = "")
{
    HTTP::Cookie::Cookie c;
    c.name = MUST(AK::String::from_utf8(AK::StringView { name, strlen(name) }));
    c.value = MUST(AK::String::from_utf8(AK::StringView { value, strlen(value) }));
    c.domain = MUST(AK::String::from_utf8(AK::StringView { domain, strlen(domain) }));
    c.path = MUST(AK::String::from_utf8(AK::StringView { path, strlen(path) }));
    c.persistent = persistent;
    c.creation_time = AK::UnixDateTime::from_milliseconds_since_epoch(creationMs);
    c.last_access_time = AK::UnixDateTime::from_milliseconds_since_epoch(lastAccessMs);
    c.expiry_time = AK::UnixDateTime::from_milliseconds_since_epoch(expiryMs);
    c.secure = secure;
    c.http_only = httpOnly;
    c.host_only = hostOnly;
    c.same_site = sameSite;
    if (partitionKey && partitionKey[0] != '\0')
        c.partition_key = AK::Utf16String::from_utf8(AK::StringView { partitionKey, strlen(partitionKey) });
    return c;
}

QJsonObject make_session_json(QJsonArray const& tabs)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), SessionStore::kSchemaVersion);
    root.insert(QStringLiteral("tabs"), tabs);
    return root;
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication app(argc, argv);

    QTemporaryDir tempDir;
    expect(tempDir.isValid(), QStringLiteral("created isolated temp dir"));

    // 1. Chrome-rule restore policy (shouldRestoreForSession)
    {
        QString const sessionPath = tempDir.filePath(QStringLiteral("state/session.json"));
        expect(!SessionCookiesStore::shouldRestoreForSession(false, false, sessionPath),
            QStringLiteral("policy: disabled persistence never restores"));
        expect(!SessionCookiesStore::shouldRestoreForSession(true, true, sessionPath),
            QStringLiteral("policy: --reset-session never restores"));
        expect(!SessionCookiesStore::shouldRestoreForSession(true, false, sessionPath),
            QStringLiteral("policy: missing session.json does not restore"));

        // Empty tabs array -> no tabs restored -> do not restore session cookies
        expect(SessionStore::saveJsonToFile(sessionPath, make_session_json({})),
            QStringLiteral("policy: write empty-tabs session.json"));
        expect(!SessionCookiesStore::shouldRestoreForSession(true, false, sessionPath),
            QStringLiteral("policy: empty tabs list does not restore"));

        // Only legacy blank / Start tabs -> do not restore
        QJsonArray blankTabs;
        blankTabs.append(QJsonObject { { QStringLiteral("url"), QStringLiteral("about:blank") }, { QStringLiteral("title"), QStringLiteral("Blank") } });
        blankTabs.append(QJsonObject { { QStringLiteral("url"), QStringLiteral("about:srcdoc") }, { QStringLiteral("title"), QStringLiteral("Ravel — Start") } });
        expect(SessionStore::saveJsonToFile(sessionPath, make_session_json(blankTabs)),
            QStringLiteral("policy: write blank-only session.json"));
        expect(!SessionCookiesStore::shouldRestoreForSession(true, false, sessionPath),
            QStringLiteral("policy: blank-only tabs do not restore"));

        // Real tab present -> restores when persistence enabled and not resetting
        QJsonArray realTabs;
        realTabs.append(QJsonObject {
            { QStringLiteral("url"), QStringLiteral("https://www.youtube.com/watch?v=dQw4w9WgXcQ") },
            { QStringLiteral("title"), QStringLiteral("YouTube") },
        });
        QByteArray const goodBytes = SessionStore::encodeSession(make_session_json(realTabs));
        expect(SessionStore::saveBytesToFile(sessionPath, goodBytes),
            QStringLiteral("policy: write real-tab session.json"));
        expect(SessionCookiesStore::shouldRestoreForSession(true, false, sessionPath),
            QStringLiteral("policy: real tab restores session cookies"));
        expect(!SessionCookiesStore::shouldRestoreForSession(true, true, sessionPath),
            QStringLiteral("policy: --reset-session overrides real-tab session.json"));
        expect(!SessionCookiesStore::shouldRestoreForSession(false, false, sessionPath),
            QStringLiteral("policy: disabled persistence overrides real-tab session.json"));

        // Damaged primary session.json with valid .last-good backup -> still restores
        expect(SessionStore::saveBackupBytesToFile(SessionStore::lastGoodBackupPath(sessionPath), goodBytes),
            QStringLiteral("policy: write .last-good backup"));
        expect(SessionStore::saveBytesToFile(sessionPath, QByteArrayLiteral("{truncated")),
            QStringLiteral("policy: corrupt primary session.json"));
        expect(SessionCookiesStore::shouldRestoreForSession(true, false, sessionPath),
            QStringLiteral("policy: damaged session.json falls back to valid .last-good backup"));
    }

    // 2. Capture, deterministic encoding, 0600/0700 file permissions, and full CookieJar round-trip
    {
        qint64 const nowMs = 1800000000000LL;
        qint64 const sessionExpiryMs = 32503680000000LL; // year 3000 sentinel (Ladybird convention)

        auto srcJar = WebView::CookieJar::create(WebView::IsPrivate::No);
        srcJar->update_cookie(make_cookie(
            "wide", "1", "youtube.com", "/", /*persistent=*/false,
            nowMs - 5000, nowMs - 1000, sessionExpiryMs,
            /*secure=*/true, /*httpOnly=*/false, /*hostOnly=*/false,
            HTTP::Cookie::SameSite::Lax));
        srcJar->update_cookie(make_cookie(
            "sid", "tok-abc", "app.example.test", "/dash", /*persistent=*/false,
            nowMs - 4000, nowMs - 500, sessionExpiryMs,
            /*secure=*/true, /*httpOnly=*/true, /*hostOnly=*/true,
            HTTP::Cookie::SameSite::Strict, "https://top.example.test"));
        srcJar->update_cookie(make_cookie(
            "persist_login", "keep-me", "youtube.com", "/", /*persistent=*/true,
            nowMs - 9000, nowMs - 200, nowMs + 86400000LL,
            /*secure=*/true, /*httpOnly=*/true, /*hostOnly=*/false,
            HTTP::Cookie::SameSite::Lax));
        srcJar->update_cookie(make_cookie(
            "stale_sess", "gone", "youtube.com", "/", /*persistent=*/false,
            nowMs - 9000, nowMs - 8000, nowMs - 1000,
            /*secure=*/false, /*httpOnly=*/false, /*hostOnly=*/true,
            HTTP::Cookie::SameSite::Default));

        QVector<SessionCookieRecord> const captured1 = SessionCookiesStore::captureFromJar(*srcJar, nowMs);
        QVector<SessionCookieRecord> const captured2 = SessionCookiesStore::captureFromJar(*srcJar, nowMs);
        expect(captured1.size() == 2, QStringLiteral("capture keeps only live session-only cookies (count=%1)").arg(captured1.size()));
        expect(SessionCookiesStore::encodeSnapshot(captured1) == SessionCookiesStore::encodeSnapshot(captured2),
            QStringLiteral("snapshot encoding is deterministic across repeated captures"));

        QByteArray const encoded = SessionCookiesStore::encodeSnapshot(captured1);
        expect(!encoded.contains("persist_login"), QStringLiteral("persistent cookies are excluded from snapshot"));
        expect(!encoded.contains("stale_sess"), QStringLiteral("expired session cookies are excluded from snapshot"));

        QString const snapPath = SessionCookiesStore::defaultSnapshotPathForProfileData(
            tempDir.filePath(QStringLiteral("profile/data")));
        expect(SessionCookiesStore::saveSnapshotBytes(snapPath, encoded),
            QStringLiteral("atomic saveSnapshotBytes succeeds"));

        struct stat dirStat {};
        struct stat fileStat {};
        expect(::stat(QFile::encodeName(QFileInfo(snapPath).absolutePath()).constData(), &dirStat) == 0
                && (dirStat.st_mode & 0777) == 0700,
            QStringLiteral("snapshot parent directory has 0700 owner-only permissions"));
        expect(::stat(QFile::encodeName(snapPath).constData(), &fileStat) == 0
                && (fileStat.st_mode & 0777) == 0600,
            QStringLiteral("snapshot file has 0600 owner-only permissions"));

        auto dstJar = WebView::CookieJar::create(WebView::IsPrivate::No);
        int const restored = SessionCookiesStore::restoreFileIntoJar(*dstJar, snapPath, nowMs);
        expect(restored == 2, QStringLiteral("restored both session cookies into fresh jar (count=%1)").arg(restored));

        auto const dstAll = dstJar->get_all_cookies();
        expect(dstAll.size() == 2, QStringLiteral("fresh jar holds exactly 2 restored session cookies"));

        bool foundWide = false;
        bool foundSid = false;
        for (auto const& c : dstAll) {
            if (c.name == "wide"sv) {
                foundWide = (c.value == "1"sv
                    && c.domain == "youtube.com"sv
                    && c.path == "/"sv
                    && c.secure
                    && !c.http_only
                    && !c.host_only
                    && !c.persistent
                    && c.same_site == HTTP::Cookie::SameSite::Lax
                    && c.partition_key.is_empty());
            } else if (c.name == "sid"sv) {
                foundSid = (c.value == "tok-abc"sv
                    && c.domain == "app.example.test"sv
                    && c.path == "/dash"sv
                    && c.secure
                    && c.http_only
                    && c.host_only
                    && !c.persistent
                    && c.same_site == HTTP::Cookie::SameSite::Strict
                    && c.partition_key == u"https://top.example.test"sv);
            }
        }
        expect(foundWide, QStringLiteral("restored wide=1 preserves every attribute and remains non-persistent"));
        expect(foundSid, QStringLiteral("restored partitioned HttpOnly Strict cookie preserves every attribute"));

        // Verify Ladybird's own cookie matching serves wide=1 for www.youtube.com/watch
        auto ytUrl = URL::Parser::basic_parse("https://www.youtube.com/watch?v=123"sv);
        expect(ytUrl.has_value(), QStringLiteral("parsed YouTube URL"));
        auto const header = dstJar->get_cookie(
            *ytUrl,
            HTTP::Cookie::Source::Http,
            {},
            HTTP::Cookie::SameSiteContext::same_site());
        expect(header == "wide=1"sv, QStringLiteral("CookieJar matches restored wide=1 on subdomain watch request"));

        // 3. Merge precedence: newer snapshot beats older DB cookie; newer DB cookie beats older snapshot
        auto mergeJar = WebView::CookieJar::create(WebView::IsPrivate::No);
        mergeJar->update_cookie(make_cookie(
            "wide", "0", "youtube.com", "/", /*persistent=*/false,
            nowMs - 8000, nowMs - 6000, sessionExpiryMs,
            /*secure=*/true, /*httpOnly=*/false, /*hostOnly=*/false,
            HTTP::Cookie::SameSite::Lax));
        mergeJar->update_cookie(make_cookie(
            "sid", "newer-db-tok", "app.example.test", "/dash", /*persistent=*/false,
            nowMs - 100, nowMs - 50, sessionExpiryMs,
            /*secure=*/true, /*httpOnly=*/true, /*hostOnly=*/true,
            HTTP::Cookie::SameSite::Strict, "https://top.example.test"));

        int const merged = SessionCookiesStore::restoreFileIntoJar(*mergeJar, snapPath, nowMs);
        expect(merged == 1, QStringLiteral("merge updates only stale cookie (merged=%1)").arg(merged));

        auto const mergedWide = mergeJar->get_cookie(*ytUrl, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site());
        expect(mergedWide == "wide=1"sv, QStringLiteral("newer snapshot cookie overwrote stale DB value"));

        bool keptNewerSid = false;
        for (auto const& c : mergeJar->get_all_cookies()) {
            if (c.name == "sid"sv && c.value == "newer-db-tok"sv)
                keptNewerSid = true;
        }
        expect(keptNewerSid, QStringLiteral("newer DB cookie was not downgraded by older snapshot"));

        // 4. Corrupt file handling & removeSnapshot
        QString const badPath = tempDir.filePath(QStringLiteral("profile/data/bad-cookies.json"));
        expect(SessionStore::saveBytesToFile(badPath, QByteArrayLiteral("{broken")),
            QStringLiteral("wrote corrupt cookie snapshot"));
        auto emptyJar = WebView::CookieJar::create(WebView::IsPrivate::No);
        expect(SessionCookiesStore::restoreFileIntoJar(*emptyJar, badPath, nowMs) == 0,
            QStringLiteral("corrupt snapshot safely restores 0 cookies"));

        expect(SessionCookiesStore::removeSnapshot(snapPath) && !QFileInfo::exists(snapPath),
            QStringLiteral("removeSnapshot deletes existing snapshot"));
        expect(SessionCookiesStore::removeSnapshot(snapPath),
            QStringLiteral("removeSnapshot succeeds when file is already absent"));
    }

    if (g_failures > 0) {
        std::cerr << "ravel-session-cookies-tests FAILED (" << g_failures << "/" << g_checks << " failed)\n";
        return 1;
    }
    std::cout << "ravel-session-cookies-tests OK (" << g_checks << "/" << g_checks << " checks passed)\n";
    return 0;
}
