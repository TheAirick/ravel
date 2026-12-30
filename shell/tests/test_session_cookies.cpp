#include "config/RavelConfig.h"
#include "model/SessionCookiesStore.h"
#include "model/SessionStore.h"
#include "model/TabManager.h"

#include <AK/Time.h>
#include <LibHTTP/Cookie/Cookie.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebView/CookieJar.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>

#include <dirent.h>
#include <functional>
#include <iostream>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>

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

        // RAV-99: Only javascript:/data: tabs -> no restorable tabs -> do not restore session cookies
        QJsonArray unsafeTabs;
        unsafeTabs.append(QJsonObject { { QStringLiteral("url"), QStringLiteral("javascript:alert(1)") }, { QStringLiteral("title"), QStringLiteral("JS") } });
        unsafeTabs.append(QJsonObject { { QStringLiteral("url"), QStringLiteral("data:text/html,hi") }, { QStringLiteral("title"), QStringLiteral("Data") } });
        expect(SessionStore::saveJsonToFile(sessionPath, make_session_json(unsafeTabs)),
            QStringLiteral("policy: write unsafe-only session.json"));
        expect(!SessionCookiesStore::shouldRestoreForSession(true, false, sessionPath),
            QStringLiteral("policy: javascript/data-only tabs do not restore session cookies"));

        // RAV-99: file: tabs are allowed on save/restore, so they count as restorable
        QJsonArray fileTabs;
        fileTabs.append(QJsonObject { { QStringLiteral("url"), QStringLiteral("file:///tmp/local.html") }, { QStringLiteral("title"), QStringLiteral("File") } });
        expect(SessionStore::saveJsonToFile(sessionPath, make_session_json(fileTabs)),
            QStringLiteral("policy: write file-tab session.json"));
        expect(SessionCookiesStore::shouldRestoreForSession(true, false, sessionPath),
            QStringLiteral("policy: file tabs count as restorable for session cookies"));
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

    auto waitFor = [](std::function<bool()> const& pred, int timeoutMs = 5000) -> bool {
        QElapsedTimer timer;
        timer.start();
        while (!pred()) {
            if (timer.elapsed() >= timeoutMs)
                return false;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(5);
        }
        return true;
    };

    // 5. RAV-81 N1: skip rewrites when only lastAccessTime changed; DirSync::No on background saves
    {
        qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
        qint64 const sessionExpiryMs = 32503680000000LL;

        auto jar = WebView::CookieJar::create(WebView::IsPrivate::No);
        jar->update_cookie(make_cookie(
            "wide", "1", "youtube.com", "/", /*persistent=*/false,
            nowMs - 5000, nowMs - 2000, sessionExpiryMs,
            /*secure=*/true, /*httpOnly=*/false, /*hostOnly=*/false,
            HTTP::Cookie::SameSite::Lax));

        auto const snapA = SessionCookiesStore::captureFromJar(*jar, nowMs);
        auto snapB = snapA;
        snapB[0].lastAccessTimeMs += 5000;
        expect(SessionCookiesStore::sameSnapshotContent(snapA, snapB),
            QStringLiteral("N1: sameSnapshotContent ignores lastAccessTimeMs-only differences"));
        snapB[0].value = QStringLiteral("0");
        expect(!SessionCookiesStore::sameSnapshotContent(snapA, snapB),
            QStringLiteral("N1: sameSnapshotContent detects value changes"));

        QString const snapPath = tempDir.filePath(QStringLiteral("n1/session-cookies.json"));
        SessionCookiesStore store;
        store.setPersistenceEnabled(true);
        store.setSnapshotPath(snapPath);
        store.setJarProviderForTesting([&jar]() { return jar.ptr(); });

        auto const futurePath = tempDir.filePath(QStringLiteral("future/session-cookies.json"));
        QByteArray const future = QByteArrayLiteral("{\"version\":99,\"cookies\":[]}");
        expect(SessionStore::saveBytesToFile(futurePath, future), QStringLiteral("future cookie fixture"));
        expect(!SessionCookiesStore::removeSnapshot(futurePath), QStringLiteral("startup cleanup preserves newer cookies"));
        expect(!SessionCookiesStore::saveSnapshotBytes(futurePath, QByteArrayLiteral("{}")),
            QStringLiteral("direct saves preserve newer cookies"));
        store.setSnapshotPath(futurePath);
        store.saveInBackground();
        expect(!store.saveNow() && store.waitForIdle() && SessionStore::inspectJsonFile(futurePath).rawBytes == future,
            QStringLiteral("newer cookie snapshot survives both save paths"));
        store.setSnapshotPath(snapPath);

        int const dirSyncBefore = SessionStore::directorySyncCountForTesting();
        expect(store.saveNow(), QStringLiteral("N1: initial saveNow succeeds"));
        expect(store.writeCountForTesting() == 1, QStringLiteral("N1: initial saveNow performs 1 write"));
        expect(SessionStore::directorySyncCountForTesting() == dirSyncBefore + 1,
            QStringLiteral("N1: saveNow uses DirSync::Yes"));

        // Bump only last_access_time (same as a read-only cookie access during page navigation/XHR)
        jar->update_cookie(make_cookie(
            "wide", "1", "youtube.com", "/", /*persistent=*/false,
            nowMs - 5000, nowMs + 5000, sessionExpiryMs,
            /*secure=*/true, /*httpOnly=*/false, /*hostOnly=*/false,
            HTTP::Cookie::SameSite::Lax));

        store.saveInBackground();
        expect(store.waitForIdle(), QStringLiteral("N1: background save finishes"));
        expect(store.writeCountForTesting() == 1,
            QStringLiteral("N1: background save skips rewrite when only lastAccessTime changed"));
        expect(store.skippedWriteCountForTesting() == 1,
            QStringLiteral("N1: skippedWriteCount increments on lastAccessTime-only background save"));
        expect(SessionStore::directorySyncCountForTesting() == dirSyncBefore + 1,
            QStringLiteral("N1: skipped background save performs no directory fsync"));

        // Sync save with only lastAccessTime changed after an already dir-synced write also skips.
        expect(store.saveNow(), QStringLiteral("N1: saveNow with unchanged content succeeds"));
        expect(store.writeCountForTesting() == 1 && store.skippedWriteCountForTesting() == 2,
            QStringLiteral("N1: saveNow skips rewrite when already dir-synced with unchanged content"));
        expect(SessionStore::directorySyncCountForTesting() == dirSyncBefore + 1,
            QStringLiteral("N1: skipped saveNow performs no extra directory fsync"));

        // Mutate cookie value -> background save must write and sync the containing directory.
        jar->update_cookie(make_cookie(
            "wide", "0", "youtube.com", "/", /*persistent=*/false,
            nowMs - 5000, nowMs + 9000, sessionExpiryMs,
            /*secure=*/true, /*httpOnly=*/false, /*hostOnly=*/false,
            HTTP::Cookie::SameSite::Lax));
        store.saveInBackground();
        expect(store.waitForIdle(), QStringLiteral("N1: mutated background save finishes"));
        expect(store.writeCountForTesting() == 2,
            QStringLiteral("N1: background save writes when cookie value changed"));
        expect(SessionStore::directorySyncCountForTesting() == dirSyncBefore + 2,
            QStringLiteral("N1: background save syncs the directory"));

        auto verifyJar = WebView::CookieJar::create(WebView::IsPrivate::No);
        expect(SessionCookiesStore::restoreFileIntoJar(*verifyJar, snapPath, nowMs) == 1,
            QStringLiteral("N1: mutated background snapshot restores 1 cookie"));
        auto const ytUrl = URL::Parser::basic_parse("https://www.youtube.com/watch?v=123"sv);
        expect(ytUrl.has_value()
                && verifyJar->get_cookie(*ytUrl, HTTP::Cookie::Source::Http, {}, HTTP::Cookie::SameSiteContext::same_site()) == "wide=0"sv,
            QStringLiteral("N1: disk snapshot reflects updated value wide=0"));

        // A successful background write is already durable at quit.
        expect(store.saveNow(), QStringLiteral("N1: final saveNow after background write succeeds"));
        expect(SessionStore::directorySyncCountForTesting() == dirSyncBefore + 2,
            QStringLiteral("N1: saveNow skips an already durable background snapshot"));

        store.shutdown();
    }

    // 6. RAV-81 N2: periodic 30 s refresh while non-private tabs are open, writing only on change
    {
        expect(SessionCookiesStore::kRefreshIntervalMs == 30000,
            QStringLiteral("N2: default periodic refresh interval is 30 seconds"));

        qint64 const nowMs = QDateTime::currentMSecsSinceEpoch();
        qint64 const sessionExpiryMs = 32503680000000LL;
        auto jar = WebView::CookieJar::create(WebView::IsPrivate::No);

        Ravel::RavelConfig cfg(/*autoLoadFromDisk=*/false);
        Ravel::TabManager tabs;
        tabs.setConfigForTesting(&cfg);

        QString const snapPath = tempDir.filePath(QStringLiteral("n2/session-cookies.json"));
        SessionCookiesStore store;
        store.setPersistenceEnabled(true);
        store.setSnapshotPath(snapPath);
        store.setJarProviderForTesting([&jar]() { return jar.ptr(); });
        store.setRefreshIntervalForTesting(25);
        store.bindTabManager(&tabs);

        expect(!store.refreshTimerActiveForTesting(),
            QStringLiteral("N2: refresh timer is stopped when no tabs are open"));

        // A tab in a Sandboxed Space must NOT start the shared-session refresh timer.
        QString const defaultWs = tabs.activeWorkspaceId();
        QString const sandboxWs = tabs.createWorkspace(QStringLiteral("Sandbox"));
        cfg.setSpaceLoginsMode(sandboxWs, QStringLiteral("sandboxed"));
        tabs.switchWorkspace(sandboxWs);
        int const sandboxTab = tabs.createTab(QStringLiteral("https://sandbox.example.test/"), true);
        expect(sandboxTab > 0 && !store.refreshTimerActiveForTesting(),
            QStringLiteral("N2: refresh timer stays stopped when only Sandboxed tabs are open"));

        // Opening a non-private tab starts the refresh timer and catches jar mutations with no navigation/input.
        jar->update_cookie(make_cookie(
            "wide", "1", "youtube.com", "/", /*persistent=*/false,
            nowMs - 2000, nowMs - 1000, sessionExpiryMs,
            /*secure=*/true, /*httpOnly=*/false, /*hostOnly=*/false,
            HTTP::Cookie::SameSite::Lax));
        tabs.switchWorkspace(defaultWs);
        int const normalTab = tabs.createTab(QStringLiteral("https://www.youtube.com/watch?v=123"), true);
        expect(normalTab > 0 && store.refreshTimerActiveForTesting(),
            QStringLiteral("N2: refresh timer starts when a non-private tab is open"));

        expect(waitFor([&]() { return store.writeCountForTesting() >= 1; }),
            QStringLiteral("N2: periodic refresh writes initial session cookie snapshot"));
        expect(store.waitForIdle(), QStringLiteral("N2: initial periodic refresh settles"));
        expect(store.writeCountForTesting() == 1,
            QStringLiteral("N2: initial periodic refresh wrote exactly once"));

        // Subsequent ticks with only last_access_time changes must skip disk writes.
        jar->update_cookie(make_cookie(
            "wide", "1", "youtube.com", "/", /*persistent=*/false,
            nowMs - 2000, nowMs + 4000, sessionExpiryMs,
            /*secure=*/true, /*httpOnly=*/false, /*hostOnly=*/false,
            HTTP::Cookie::SameSite::Lax));
        expect(waitFor([&]() { return store.skippedWriteCountForTesting() >= 2; }),
            QStringLiteral("N2: subsequent refresh ticks skip writes when nothing changed"));
        expect(store.writeCountForTesting() == 1,
            QStringLiteral("N2: writeCount remains 1 across unchanged refresh ticks"));

        // Delete the cookie directly in the jar (simulating a mid-page XHR/JS removal without navigation or input).
        WebView::CookieStorageKey const wideKey {
            MUST(AK::String::from_utf8("wide"sv)),
            MUST(AK::String::from_utf8("youtube.com"sv)),
            /*host_only=*/false,
            MUST(AK::String::from_utf8("/"sv)),
            {},
        };
        expect(jar->delete_cookie(wideKey), QStringLiteral("N2: deleted wide cookie from jar"));
        expect(waitFor([&]() { return store.writeCountForTesting() >= 2; }),
            QStringLiteral("N2: periodic refresh detects cookie deletion and rewrites snapshot"));
        expect(store.waitForIdle(), QStringLiteral("N2: post-deletion periodic refresh settles"));

        auto checkJar = WebView::CookieJar::create(WebView::IsPrivate::No);
        expect(SessionCookiesStore::restoreFileIntoJar(*checkJar, snapPath, nowMs) == 0,
            QStringLiteral("N2: updated snapshot reflects cookie deletion (0 cookies restored)"));

        // Unloading the last non-private tab stops the timer; closing it also keeps it stopped.
        expect(tabs.unloadTab(normalTab), QStringLiteral("N2: unload non-private tab succeeds"));
        expect(!store.refreshTimerActiveForTesting(),
            QStringLiteral("N2: refresh timer stops when last non-private tab is unloaded"));
        expect(tabs.activateTab(normalTab), QStringLiteral("N2: waking non-private tab succeeds"));
        expect(store.refreshTimerActiveForTesting(),
            QStringLiteral("N2: refresh timer restarts when non-private tab wakes"));
        expect(tabs.closeTab(normalTab), QStringLiteral("N2: closing non-private tab succeeds"));
        expect(!store.refreshTimerActiveForTesting(),
            QStringLiteral("N2: refresh timer stops when last non-private tab is closed"));

        store.shutdown();
    }

    // 7. RAV-81 N3: temp file is 0600 before publication even under permissive umask
    {
        mode_t const prevMask = ::umask(0022);
        QString const dirPath = tempDir.filePath(QStringLiteral("n3"));
        QString const targetPath = QDir(dirPath).filePath(QStringLiteral("session-cookies.json"));
        bool sawTempFile = false;
        bool tempFileWas0600 = false;
        SessionStore::setMidWriteHookForTesting([&]() {
            QString const canonicalDir = QFileInfo(dirPath).canonicalFilePath();
            QString const prefix = (canonicalDir.isEmpty() ? dirPath : canonicalDir) + QLatin1Char('/');
            // Inspect the open file before it replaces the snapshot.
            if (DIR* procDir = ::opendir("/proc/self/fd")) {
                while (dirent* ent = ::readdir(procDir)) {
                    if (ent->d_name[0] == '.')
                        continue;
                    bool ok = false;
                    int const fd = QString::fromLatin1(ent->d_name).toInt(&ok);
                    if (!ok || fd < 0)
                        continue;
                    char linkBuf[PATH_MAX] {};
                    QByteArray const fdPath = QStringLiteral("/proc/self/fd/%1").arg(fd).toUtf8();
                    ssize_t const n = ::readlink(fdPath.constData(), linkBuf, sizeof(linkBuf) - 1);
                    if (n <= 0)
                        continue;
                    linkBuf[n] = '\0';
                    QString const target = QFile::decodeName(QByteArray(linkBuf, static_cast<qsizetype>(n)));
                    if (!target.startsWith(prefix))
                        continue;
                    struct stat st {};
                    if (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
                        sawTempFile = true;
                        tempFileWas0600 = ((st.st_mode & 0777) == 0600);
                    }
                }
                ::closedir(procDir);
            }
            if (!sawTempFile) {
                QDir const d(dirPath);
                for (QFileInfo const& fi : d.entryInfoList(QDir::Files | QDir::Hidden | QDir::NoSymLinks)) {
                    struct stat st {};
                    if (::stat(QFile::encodeName(fi.absoluteFilePath()).constData(), &st) == 0) {
                        sawTempFile = true;
                        tempFileWas0600 = ((st.st_mode & 0777) == 0600);
                    }
                }
            }
        });
        bool const saved = SessionCookiesStore::saveSnapshotBytes(
            targetPath,
            QByteArrayLiteral("{\"version\":1,\"cookies\":[]}"));
        SessionStore::setMidWriteHookForTesting({});
        ::umask(prevMask);

        expect(saved, QStringLiteral("N3: saveSnapshotBytes succeeds under permissive umask 0022"));
        expect(sawTempFile && tempFileWas0600,
            QStringLiteral("N3: temp file is already 0600 before publication"));
        struct stat finalSt {};
        expect(::stat(QFile::encodeName(targetPath).constData(), &finalSt) == 0
                && (finalSt.st_mode & 0777) == 0600,
            QStringLiteral("N3: committed snapshot file has 0600 permissions"));
    }

    if (g_failures > 0) {
        std::cerr << "ravel-session-cookies-tests FAILED (" << g_failures << "/" << g_checks << " failed)\n";
        return 1;
    }
    std::cout << "ravel-session-cookies-tests OK (" << g_checks << "/" << g_checks << " checks passed)\n";
    return 0;
}
