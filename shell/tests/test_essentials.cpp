#include "config/RavelConfig.h"
#include "model/EssentialsModel.h"
#include "engine/RavelWebViewItem.h"
#include "engine/StringUtils.h"
#include "model/DownloadsManager.h"
#include "model/HistoryStore.h"
#include "model/SessionStore.h"
#include "model/SitePrefsStore.h"
#include "model/TabManager.h"

#include <LibWebCommon/HTML/FileFilter.h>

#include <QCoreApplication>
#include <QDate>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>

#include <cmath>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

namespace {

int g_failures = 0;
QString const testPng = QStringLiteral("data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP438AAAAQBAYDFKhhdAAAAAElFTkSuQmCC");

void check(bool condition, char const* message)
{
    if (condition) {
        std::cout << "PASS: " << message << '\n';
    } else {
        std::cerr << "FAIL: " << message << '\n';
        ++g_failures;
    }
}

void test_history_store()
{
    QTemporaryDir tempDir;
    check(tempDir.isValid(), "HistoryStore: created isolated temp directory");
    QString const histPath = tempDir.filePath(QStringLiteral("ravel/history.json"));

    // 1. URL filtering
    check(Ravel::HistoryStore::isRecordableUrl(QStringLiteral("https://ravelbrowser.com/docs")),
        "HistoryStore: accepts https:// URL");
    check(Ravel::HistoryStore::isRecordableUrl(QStringLiteral("http://127.0.0.1:8080/page")),
        "HistoryStore: accepts http:// loopback URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QStringLiteral("ravel://settings")),
        "HistoryStore: rejects ravel:// internal URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QStringLiteral("about:blank")),
        "HistoryStore: rejects about: URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QStringLiteral("data:text/html,hi")),
        "HistoryStore: rejects data: URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QStringLiteral("file:///etc/passwd")),
        "HistoryStore: rejects file:// URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QStringLiteral("javascript:alert(1)")),
        "HistoryStore: rejects javascript: URL");
    check(!Ravel::HistoryStore::isRecordableUrl(QString()),
        "HistoryStore: rejects empty URL");

    // 2. Disabled persistence MUST NOT write to disk
    {
        Ravel::HistoryStore disabled(/*standaloneForTesting=*/true);
        disabled.setPersistenceEnabled(false);
        disabled.recordVisit(QStringLiteral("https://no-write.example/a"), QStringLiteral("No Write"), {}, {}, 10000);
        check(!disabled.saveNow(), "HistoryStore: suppresses disk writes when persistenceEnabled is false");
    }

    // 3. Record visits, rapid-reload dedup, search ranking, remove, clear, and atomic 0700/0600 persistence
    {
        Ravel::HistoryStore store(/*standaloneForTesting=*/true);
        store.setHistoryPathForTesting(histPath);
        store.setPersistenceEnabled(true);

        qint64 const t0 = 1700000000000LL;
        store.recordVisit(QStringLiteral("https://nixos.org/manual"), QStringLiteral("NixOS Manual"), {}, QStringLiteral("default"), t0);
        store.recordVisit(QStringLiteral("https://nixos.org/manual"), QStringLiteral("NixOS Manual Updated"), {}, QStringLiteral("default"), t0 + 2000);
        check(store.count() == 1
                && store.entries().at(0).visitCount == 1
                && store.entries().at(0).title == QStringLiteral("NixOS Manual Updated"),
            "HistoryStore: deduplicates rapid reload within 5s without bumping visitCount");

        store.recordVisit(QStringLiteral("https://nixos.org/manual"), QStringLiteral("NixOS Manual"), {}, QStringLiteral("default"), t0 + 10000);
        check(store.count() == 1 && store.entries().at(0).visitCount == 2,
            "HistoryStore: increments visitCount on revisit after dedup window");

        store.recordVisit(QStringLiteral("https://ladybird.org/"), QStringLiteral("Ladybird Browser"), {}, QStringLiteral("default"), t0 + 20000);
        store.recordVisit(QStringLiteral("ravel://settings"), QStringLiteral("Settings"), {}, QStringLiteral("default"), t0 + 25000);
        check(store.count() == 2, "HistoryStore: ignores internal URLs during recordVisit");

        QVariantList const searchRes = store.search(QStringLiteral("nixos"), 20);
        check(searchRes.size() == 1
                && searchRes.at(0).toMap().value(QStringLiteral("url")).toString() == QStringLiteral("https://nixos.org/manual")
                && searchRes.at(0).toMap().value(QStringLiteral("host")).toString() == QStringLiteral("nixos.org"),
            "HistoryStore: search finds matching entry with host metadata");

        check(Ravel::HistoryStore::formatRelativeTime(t0, t0 + 15000) == QStringLiteral("Just now")
                && Ravel::HistoryStore::formatRelativeTime(t0, t0 + 125000) == QStringLiteral("2m ago")
                && Ravel::HistoryStore::formatRelativeTime(t0, t0 + 7300000) == QStringLiteral("2h ago"),
            "HistoryStore: formats relative timestamps cleanly");

        check(store.saveNow(), "HistoryStore: writes history.json atomically");

        QFileInfo const fileInfo(histPath);
        QFile::Permissions const fPerms = fileInfo.permissions();
        QFile::Permissions const dPerms = QFileInfo(fileInfo.absolutePath()).permissions();
        check((fPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ReadOther | QFileDevice::WriteOther)) == 0
                && (dPerms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
                               | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther)) == 0,
            "HistoryStore: enforces 0700 state directory and 0600 JSON file permissions");

        Ravel::HistoryStore reloaded(/*standaloneForTesting=*/true);
        reloaded.setHistoryPathForTesting(histPath);
        reloaded.setPersistenceEnabled(true);
        check(reloaded.load() && reloaded.count() == 2
                && reloaded.urlAt(0) == QStringLiteral("https://ladybird.org/")
                && reloaded.urlAt(1) == QStringLiteral("https://nixos.org/manual"),
            "HistoryStore: reloads persisted history in MRU order");

        check(reloaded.removeEntry(QStringLiteral("https://nixos.org/manual")) && reloaded.count() == 1,
            "HistoryStore: removeEntry deletes matching URL");
        reloaded.clearHistory();
        check(reloaded.count() == 0, "HistoryStore: clearHistory empties all entries");
    }

    // 3a. RAV-250: a page is titled with its own address until it gives a name. The known name stays until then.
    {
        Ravel::HistoryStore store(/*standaloneForTesting=*/true);
        QString const page = QStringLiteral("https://known.example/a%20page?x=1");
        qint64 const t0 = 1700000000000LL;
        store.recordVisit(page, QStringLiteral("Known name"), {}, {}, t0);
        QStringList names;
        qint64 at = t0;
        for (QString const& title : { page, page + QStringLiteral("#part"), QString(), QStringLiteral("  "), Ravel::HistoryStore::sanitizeUrlForHistory(page) }) {
            store.recordVisit(page + QStringLiteral("#part"), title, {}, {}, at += 60000);
            names.append(store.entries().at(0).title);
        }
        check(store.count() == 1 && names.count(QStringLiteral("Known name")) == 5 && store.entries().at(0).visitCount == 6,
            "HistoryStore: a visit without a name keeps the known one and still counts");
        store.recordVisit(page, QStringLiteral("New name"), {}, {}, at + 60000);
        check(store.entries().at(0).title == QStringLiteral("New name"), "HistoryStore: a new name always wins");
        store.recordVisit(page, QStringLiteral("https://other.example/"), {}, {}, at + 120000);
        check(store.entries().at(0).title == QStringLiteral("https://other.example/"), "HistoryStore: a name that looks like another address is a name");
        store.recordVisit(QStringLiteral("https://unnamed.example/file.txt"), QStringLiteral("https://unnamed.example/file.txt"), {}, {}, at + 180000);
        check(store.entries().at(0).title == QStringLiteral("https://unnamed.example/file.txt"), "HistoryStore: a new page without a name shows its address");
        store.recordVisit(QStringLiteral("https://unnamed.example/file.txt"), QStringLiteral("Named at last"), {}, {}, at + 240000);
        check(store.entries().at(0).title == QStringLiteral("Named at last"), "HistoryStore: a first name replaces the address");
    }

    // 3b. RAV-239: "Can't reach ..." entries saved by earlier versions. Only what is certainly a visit that never
    // worked goes; a page that may have been real stays, under its site's name.
    {
        QString const errorsPath = tempDir.filePath(QStringLiteral("errors/history.json"));
        QDir().mkpath(QFileInfo(errorsPath).absolutePath());
        auto entry = [](char const* url, QString const& title, int visits) {
            return QJsonObject { { QStringLiteral("url"), QString::fromUtf8(url) }, { QStringLiteral("title"), title },
                { QStringLiteral("visitedAtMs"), 1700000000000.0 }, { QStringLiteral("visitCount"), visits } };
        };
        QString const cant = QStringLiteral(u"Can\u2019t reach ");
        QFile file(errorsPath);
        check(file.open(QIODevice::WriteOnly), "HistoryStore: wrote a history with error pages");
        file.write(QJsonDocument(QJsonObject {
            { QStringLiteral("version"), 1 },
            { QStringLiteral("hostFavicons"), QJsonObject { { QStringLiteral("icon.example"), testPng } } },
            { QStringLiteral("entries"), QJsonArray {
                entry("https://typo.example/", cant + QStringLiteral("typo.example"), 1),
                entry("http://typo.example:8080/a", cant + QStringLiteral("typo.example:8080"), 1),
                entry("http://[::1]:9/", cant + QStringLiteral("[::1]:9"), 1),
                entry("https://xn--mnchen-3ya.example/", cant + QStringLiteral("xn--mnchen-3ya.example"), 1),
                entry("https://badcert.example/", QStringLiteral(u"Can\u2019t connect securely to badcert.example"), 1),
                entry("https://often.example/", cant + QStringLiteral("often.example"), 7),
                entry("https://icon.example/once", cant + QStringLiteral("icon.example"), 1),
                entry("https://known.example/", QStringLiteral("A known site"), 3),
                entry("https://known.example/once", cant + QStringLiteral("known.example"), 1),
                entry("https://blog.example/", cant + QStringLiteral("typo.example"), 1),
                entry("https://song.example/", cant + QStringLiteral("song.example, the song"), 1),
                entry("https://ascii.example/", QStringLiteral("Can't reach ascii.example"), 1),
                entry("https://twice.example/#a", QStringLiteral("Twice"), 1),
                entry("https://twice.example/#b", cant + QStringLiteral("twice.example"), 1),
                entry("https://again.example/#a", cant + QStringLiteral("again.example"), 1),
                entry("https://again.example/#b", QStringLiteral("Again"), 1),
            } } }).toJson());
        file.close();
        Ravel::HistoryStore cleaned(/*standaloneForTesting=*/true);
        cleaned.setHistoryPathForTesting(errorsPath);
        cleaned.setPersistenceEnabled(true);
        check(cleaned.load(), "HistoryStore: loads a history with error pages");
        QStringList left;
        for (auto const& e : cleaned.entries())
            left.append(QStringLiteral("%1 = %2 x%3").arg(e.url, e.title).arg(e.visitCount));
        QStringList const want {
            QStringLiteral("https://often.example/ = often.example x7"),
            QStringLiteral("https://icon.example/once = icon.example x1"),
            QStringLiteral("https://known.example/ = A known site x3"),
            QStringLiteral("https://known.example/once = known.example x1"),
            QStringLiteral("https://blog.example/ = ") + cant + QStringLiteral("typo.example x1"),
            QStringLiteral("https://song.example/ = ") + cant + QStringLiteral("song.example, the song x1"),
            QStringLiteral("https://ascii.example/ = Can't reach ascii.example x1"),
            QStringLiteral("https://twice.example/ = Twice x2"),
            QStringLiteral("https://again.example/ = Again x2"),
        };
        check(left == want, "HistoryStore: RAV-239 clears only visits that never worked, and keeps every real page");
        if (left != want)
            std::cerr << "got:\n  " << left.join(QStringLiteral("\n  ")).toStdString() << "\n";
    }

    // 4. Cap at kMaxEntries (2,000)
    {
        Ravel::HistoryStore capped(/*standaloneForTesting=*/true);
        for (int i = 0; i < Ravel::HistoryStore::kMaxEntries + 25; ++i) {
            capped.recordVisit(
                QStringLiteral("https://cap.example/page/%1").arg(i),
                QStringLiteral("Page %1").arg(i),
                {},
                QStringLiteral("default"),
                1700000000000LL + i * 10000LL);
        }
        check(capped.count() == Ravel::HistoryStore::kMaxEntries
                && capped.urlAt(0) == QStringLiteral("https://cap.example/page/%1").arg(Ravel::HistoryStore::kMaxEntries + 24),
            "HistoryStore: enforces 2,000 entry cap preserving newest visits");
    }

    // 5. Must-Fix #1/#9: Strip URL credentials and OAuth fragments in recordVisit() and load()
    {
        QString const credHistPath = tempDir.filePath(QStringLiteral("ravel/history-cred.json"));
        Ravel::HistoryStore credStore(/*standaloneForTesting=*/true);
        credStore.setHistoryPathForTesting(credHistPath);
        credStore.setPersistenceEnabled(true);

        credStore.recordVisit(
            QStringLiteral("https://alice:supersecret@auth.example/callback?ok=1#access_token=tok123"),
            QStringLiteral("Auth Callback"),
            {},
            QStringLiteral("default"),
            1700000100000LL);
        check(credStore.count() == 1
                && credStore.urlAt(0) == QStringLiteral("https://auth.example/callback?ok=1")
                && !credStore.urlAt(0).contains(QStringLiteral("supersecret"))
                && !credStore.urlAt(0).contains(QStringLiteral("access_token")),
            "HistoryStore: recordVisit strips URL userinfo credentials and fragments");

        // Legacy JSON containing credentials/fragments must ALSO be scrubbed & deduped on load()
        QString const legacyPath = tempDir.filePath(QStringLiteral("ravel/history-legacy.json"));
        {
            QJsonObject e1;
            e1.insert(QStringLiteral("url"), QStringLiteral("https://bob:pw99@legacy.example/doc#secret_frag"));
            e1.insert(QStringLiteral("title"), QStringLiteral("Legacy Doc"));
            e1.insert(QStringLiteral("faviconSource"), testPng);
            e1.insert(QStringLiteral("visitedAtMs"), 1700000200000.0);
            e1.insert(QStringLiteral("visitCount"), 1);

            QJsonObject e2;
            e2.insert(QStringLiteral("url"), QStringLiteral("https://legacy.example/doc#other"));
            e2.insert(QStringLiteral("title"), QStringLiteral("Legacy Doc"));
            e2.insert(QStringLiteral("visitedAtMs"), 1700000300000.0);
            e2.insert(QStringLiteral("visitCount"), 2);

            QJsonArray arr;
            arr.append(e1);
            arr.append(e2);
            QJsonObject root;
            root.insert(QStringLiteral("version"), 1);
            root.insert(QStringLiteral("entries"), arr);
            QDir().mkpath(QFileInfo(legacyPath).absolutePath());
            QFile f(legacyPath);
            check(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "HistoryStore: wrote legacy credentials fixture");
            f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
            f.close();
        }
        Ravel::HistoryStore legacyLoaded(/*standaloneForTesting=*/true);
        legacyLoaded.setHistoryPathForTesting(legacyPath);
        legacyLoaded.setPersistenceEnabled(true);
        check(legacyLoaded.load()
                && legacyLoaded.count() == 1
                && legacyLoaded.urlAt(0) == QStringLiteral("https://legacy.example/doc")
                && legacyLoaded.entries().at(0).visitCount == 3
                && legacyLoaded.faviconForUrl(QStringLiteral("https://legacy.example/doc")) == testPng,
            "HistoryStore: load() strips credentials/fragments, deduplicates collapsed URLs, and migrates legacy favicons");
    }

    // 6. Should-Fix #8: Deduplicated bounded per-host favicon storage (<= 512 hosts, <= 8 KiB each)
    {
        QString const favHistPath = tempDir.filePath(QStringLiteral("ravel/history-fav.json"));
        Ravel::HistoryStore favStore(/*standaloneForTesting=*/true);
        favStore.setHistoryPathForTesting(favHistPath);
        favStore.setPersistenceEnabled(true);

        QString const smallFav = testPng;
        QString const hugeFav = QStringLiteral("data:image/png;base64,") + QString(12000, QLatin1Char('A'));
        for (int i = 0; i < 10; ++i) {
            favStore.recordVisit(
                QStringLiteral("https://samehost.example/page/%1").arg(i),
                QStringLiteral("Same Host %1").arg(i),
                smallFav,
                QStringLiteral("default"),
                1700000400000LL + i * 10000LL);
        }
        favStore.recordVisit(
            QStringLiteral("https://hugefav.example/"),
            QStringLiteral("Huge Fav"),
            hugeFav,
            QStringLiteral("default"),
            1700000600000LL);

        check(favStore.faviconForUrl(QStringLiteral("https://samehost.example/page/0")) == smallFav
                && favStore.faviconForUrl(QStringLiteral("https://hugefav.example/")).isEmpty(),
            "HistoryStore: retains compact per-host favicon and drops oversized (>8 KiB) favicon data URLs");

        favStore.updateMetadataForTesting(QStringLiteral("https://samehost.example/page/0"), {},
            QStringLiteral("data:image/svg+xml;utf8,<svg/>"));
        check(favStore.faviconForUrl(QStringLiteral("https://samehost.example/")) == smallFav,
            "RAV-508: rejected SVG does not overwrite the known history PNG");
        check(favStore.saveNow(), "HistoryStore: saves deduplicated hostFavicons table");
        QFile rawJson(favHistPath);
        check(rawJson.open(QIODevice::ReadOnly), "HistoryStore: opened saved history.json for schema verification");
        QJsonObject const savedObj = QJsonDocument::fromJson(rawJson.readAll()).object();
        rawJson.close();
        QJsonObject const savedHostFavs = savedObj.value(QStringLiteral("hostFavicons")).toObject();
        QJsonArray const savedEntries = savedObj.value(QStringLiteral("entries")).toArray();
        bool anyPerEntryFav = false;
        for (QJsonValue const& v : savedEntries) {
            if (v.toObject().contains(QStringLiteral("faviconSource")))
                anyPerEntryFav = true;
        }
        check(savedHostFavs.size() == 1
                && savedHostFavs.value(QStringLiteral("samehost.example")).toString() == smallFav
                && !anyPerEntryFav,
            "HistoryStore: persists deduplicated top-level hostFavicons without repeating per-entry faviconSource");

        // Cap at 512 distinct hosts
        Ravel::HistoryStore manyHosts(/*standaloneForTesting=*/true);
        for (int i = 0; i < Ravel::HistoryStore::kMaxHostFavicons + 30; ++i) {
            manyHosts.recordVisit(
                QStringLiteral("https://h%1.example/").arg(i),
                QStringLiteral("Host %1").arg(i),
                smallFav,
                QStringLiteral("default"),
                1700001000000LL + i * 10000LL);
        }
        check(manyHosts.hostFaviconCount() == Ravel::HistoryStore::kMaxHostFavicons,
            "HistoryStore: caps per-host favicon table at 512 hosts");
    }

    // 7. RAV-73: history.json backup, quarantine on corruption, restore, never silently overwrite, clearHistory, and downgrade protection
    {
        QDate const pinnedHistoryDate(2026, 12, 18);
        Ravel::SessionStore::setDateForTesting(pinnedHistoryDate);
        auto readBytes = [](QString const& p) -> QByteArray {
            QFile f(p);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        auto isMode0600 = [](QString const& p) -> bool {
            QFile::Permissions const perms = QFile::permissions(p);
            return (perms & QFileDevice::ReadOwner) && (perms & QFileDevice::WriteOwner)
                && !(perms & QFileDevice::ReadGroup) && !(perms & QFileDevice::WriteGroup)
                && !(perms & QFileDevice::ReadOther) && !(perms & QFileDevice::WriteOther);
        };
        QString const todayStr = pinnedHistoryDate.toString(QStringLiteral("yyyy-MM-dd"));

        QString const safePath = tempDir.filePath(QStringLiteral("ravel-safe/history.json"));
        QString const lastGoodPath = safePath + QStringLiteral(".last-good");
        QByteArray savedBytes;
        {
            Ravel::HistoryStore s(/*standaloneForTesting=*/true);
            s.setHistoryPathForTesting(safePath);
            s.setPersistenceEnabled(true);
            s.recordVisit(
                QStringLiteral("https://keep.example/work"),
                QStringLiteral("Keep Work"),
                testPng,
                QStringLiteral("default"),
                1700002000000LL);
            check(s.saveNow(), "RAV-73 history: initial save succeeds");
            savedBytes = readBytes(safePath);
            check(QFileInfo::exists(lastGoodPath) && readBytes(lastGoodPath) == savedBytes && isMode0600(lastGoodPath),
                "RAV-73 history: saving non-empty history writes 0600 .last-good backup");
        }

        // Corrupt history.json -> quarantines to .damaged-YYYY-MM-DD (0600) and restores from .last-good
        {
            QFile f(safePath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write("{broken-json");
                f.close();
            }
            Ravel::HistoryStore r(/*standaloneForTesting=*/true);
            r.setHistoryPathForTesting(safePath);
            r.setPersistenceEnabled(true);
            QString const damaged1 = safePath + QStringLiteral(".damaged-") + todayStr;
            bool const loaded = r.load();
            check(loaded && r.count() == 1
                    && r.urlAt(0) == QStringLiteral("https://keep.example/work")
                    && r.faviconForUrl(QStringLiteral("https://keep.example/work")) == testPng
                    && r.property("restoredFromBackup").toBool()
                    && QFileInfo::exists(damaged1) && isMode0600(damaged1)
                    && readBytes(damaged1) == QByteArray("{broken-json")
                    && readBytes(safePath) == savedBytes,
                "RAV-73 history: corrupt history.json is quarantined and auto-restored from .last-good");

            // Empty history.json on same day gets unique -2 suffix and restores too
            QFile f2(safePath);
            if (f2.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f2.write("");
                f2.close();
            }
            Ravel::HistoryStore r2(/*standaloneForTesting=*/true);
            r2.setHistoryPathForTesting(safePath);
            r2.setPersistenceEnabled(true);
            QString const damaged2 = safePath + QStringLiteral(".damaged-") + todayStr + QStringLiteral("-2");
            check(r2.load() && r2.count() == 1 && QFileInfo::exists(damaged1) && QFileInfo::exists(damaged2)
                    && readBytes(damaged2).isEmpty() && readBytes(safePath) == savedBytes,
                "RAV-73 history: empty history.json creates unique -2 quarantine file and restores");
        }

        // clearHistory() + saveNow() intentionally clears history.json, .last-good, AND .damaged-* files
        {
            Ravel::HistoryStore clearStore(/*standaloneForTesting=*/true);
            clearStore.setHistoryPathForTesting(safePath);
            clearStore.setPersistenceEnabled(true);
            check(clearStore.load() && clearStore.count() == 1, "RAV-73 history: reloads before clearHistory");
            check(!Ravel::SessionStore::listDamagedFiles(safePath).isEmpty(),
                "RAV-73 history: quarantined .damaged-* files exist prior to clearHistory");
            QString const page = clearStore.urlAt(0);
            QString const icon = testPng;
            clearStore.clearHistory();
            clearStore.updateMetadataForTesting(page, QStringLiteral("Late title"), {});
            clearStore.updateMetadataForTesting(page, {}, icon);
            check(clearStore.count() == 0 && clearStore.hostFaviconCount() == 0,
                "RAV-464 history: late metadata cannot recreate cleared entries or host icons");
            check(clearStore.saveNow() && !QFileInfo::exists(lastGoodPath)
                    && Ravel::SessionStore::listDamagedFiles(safePath).isEmpty(),
                "RAV-464 history: clear still removes all backups after late title and icon updates");
            check(clearStore.load() && clearStore.count() == 0 && clearStore.hostFaviconCount() == 0,
                "RAV-464 history: cleared history stays empty on disk");
            clearStore.recordVisit(page);
            clearStore.updateMetadataForTesting(page, QStringLiteral("New visit"), icon);
            check(clearStore.count() == 1 && clearStore.entries().first().title == QStringLiteral("New visit")
                    && clearStore.faviconForUrl(page) == icon,
                "RAV-464 history: a real revisit accepts title and icon updates");
        }

        // Corrupt without any backup -> quarantines, refuses empty overwrite, saves once a new visit arrives
        {
            QString const noBakPath = tempDir.filePath(QStringLiteral("ravel-nobak/history.json"));
            QDir().mkpath(QFileInfo(noBakPath).absolutePath());
            {
                QFile f(noBakPath);
                if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    f.write("not-json-at-all");
                    f.close();
                }
            }
            Ravel::HistoryStore s(/*standaloneForTesting=*/true);
            s.setHistoryPathForTesting(noBakPath);
            s.setPersistenceEnabled(true);
            QString const damagedPath = noBakPath + QStringLiteral(".damaged-") + todayStr;
            check(!s.load() && s.count() == 0 && QFileInfo::exists(damagedPath) && !QFileInfo::exists(noBakPath),
                "RAV-73 history: corrupt file without backup is quarantined and load() returns false");
            s.updateMetadataForTesting(QStringLiteral("https://keep.example/work"), {}, testPng);
            check(!s.saveNow() && !QFileInfo::exists(noBakPath) && s.hostFaviconCount() == 0
                    && readBytes(damagedPath) == QByteArray("not-json-at-all"),
                "RAV-464 history: a late icon after a failed load cannot authorize an empty save");
            s.recordVisit(QStringLiteral("https://fresh-visit.example/"), QStringLiteral("Fresh"), {}, QStringLiteral("default"), 1700003000000LL);
            check(s.saveNow() && QFileInfo::exists(noBakPath) && QFileInfo::exists(damagedPath),
                "RAV-73 history: after recording a new visit, saveNow() saves while keeping .damaged-* intact");
        }

        // Newer schema version (99): loads readable entries, keeps history.json untouched, refuses overwrite
        {
            QString const newerPath = tempDir.filePath(QStringLiteral("ravel-newer/history.json"));
            QDir().mkpath(QFileInfo(newerPath).absolutePath());
            QByteArray const newerBytes = R"({"version":99,"entries":[{"url":"https://newer-hist.example/","title":"Newer","visitedAtMs":1700000000000,"visitCount":2}]})";
            {
                QFile f(newerPath);
                if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    f.write(newerBytes);
                    f.close();
                }
            }
            Ravel::HistoryStore s(/*standaloneForTesting=*/true);
            s.setHistoryPathForTesting(newerPath);
            s.setPersistenceEnabled(true);
            bool const loaded = s.load();
            s.recordVisit(QStringLiteral("https://should-not-overwrite.example/"), QStringLiteral("Skip"), {}, {}, 1700004000000LL);
            check(loaded && s.count() == 2
                    && s.property("writeProtectedForNewerVersion").toBool()
                    && !s.saveNow()
                    && readBytes(newerPath) == newerBytes
                    && !QFileInfo::exists(newerPath + QStringLiteral(".damaged-") + todayStr),
                "RAV-73 history: newer schema version 99 loads readable entries and write-protects file on disk");
        }
        Ravel::SessionStore::setDateForTesting(QDate());
    }
}

void test_downloads_manager()
{
    QTemporaryDir tempDir;
    check(tempDir.isValid(), "DownloadsManager: created isolated temp directory");
    QString const dlDir = tempDir.filePath(QStringLiteral("downloads"));
    QDir().mkpath(dlDir);

    // 1. Filename sanitization against path traversal & control characters
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("../../etc/passwd")) == QStringLiteral("passwd"),
        "DownloadsManager: sanitizeFilename strips POSIX directory traversal");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("..\\..\\Windows\\system.ini")) == QStringLiteral("system.ini"),
        "DownloadsManager: sanitizeFilename strips Windows backslash traversal");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("/etc/shadow")) == QStringLiteral("shadow"),
        "DownloadsManager: sanitizeFilename strips leading absolute paths");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral(".bashrc")) == QStringLiteral("bashrc"),
        "DownloadsManager: sanitizeFilename strips leading dotfiles");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("..")) == QStringLiteral("download")
            && Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("   ")) == QStringLiteral("download"),
        "DownloadsManager: sanitizeFilename falls back safely on empty or dot-only names");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("bad\x01\nname.txt")) == QStringLiteral("badname.txt"),
        "DownloadsManager: sanitizeFilename strips ASCII control characters");

    // Should-Fix #4: Unicode bidi/format/separator spoofing characters stripped cleanly
    {
        QString const spoofed = QStringLiteral("invoice") + QChar(0x202E) + QStringLiteral("fdp.exe");
        QString const cleaned = Ravel::DownloadsManager::sanitizeFilename(spoofed);
        check(cleaned == QStringLiteral("invoicefdp.exe"),
            "DownloadsManager: sanitizeFilename strips U+202E bidi RLO spoofing character");

        QString const isolates = QStringLiteral("doc") + QChar(0x2066) + QChar(0x200F) + QChar(0x061C)
            + QChar(0x2028) + QChar(0x2029) + QStringLiteral(".pdf");
        check(Ravel::DownloadsManager::sanitizeFilename(isolates) == QStringLiteral("doc.pdf"),
            "DownloadsManager: sanitizeFilename strips bidi isolates, marks, and line/paragraph separators");
    }

    // Should-Fix #3: UTF-8 byte cap <= 235 bytes on 200-char CJK + emoji filename without breaking surrogates
    {
        QString longCjkEmoji;
        for (int i = 0; i < 100; ++i)
            longCjkEmoji.append(QStringLiteral("\u65E5\U0001F680")); // 3-byte CJK + 4-byte emoji (surrogate pair)
        longCjkEmoji.append(QStringLiteral(".pdf"));
        QString const sanitized = Ravel::DownloadsManager::sanitizeFilename(longCjkEmoji);
        qsizetype const utf8Bytes = QFile::encodeName(sanitized).size();
        bool brokenSurrogate = false;
        for (qsizetype i = 0; i < sanitized.size(); ++i) {
            if (sanitized.at(i).isHighSurrogate()) {
                if (i + 1 >= sanitized.size() || !sanitized.at(i + 1).isLowSurrogate())
                    brokenSurrogate = true;
                else
                    ++i;
            } else if (sanitized.at(i).isLowSurrogate()) {
                brokenSurrogate = true;
            }
        }
        check(utf8Bytes <= 245
                && utf8Bytes <= Ravel::DownloadsManager::kMaxSanitizedFilenameUtf8Bytes
                && sanitized.endsWith(QStringLiteral(".pdf"))
                && !brokenSurrogate,
            "DownloadsManager: caps 200-char CJK/emoji filename to <= 235 UTF-8 bytes without splitting surrogates or losing extension");
    }

    // 2. Collision deduplication & strict directory containment
    {
        Ravel::DownloadsManager manager(true);
        auto update = [&] {
            manager.syncFromNativeDownload(17, "https://private.example/download", dlDir + "/private", 1, 2, 0.5, "downloading", {}, 1000, true, 99);
        };
        update();
        auto item = manager.items().value(0).toMap();
        check(item.value("isPrivate").toBool() && item.value("privateSessionId").toString() == "99",
            "Download rows retain their private session");
        manager.forgetDetachedDownloads();
        update();
        check(manager.items().isEmpty(), "A late private download update cannot restore cleared records");
    }
    QString const p0 = Ravel::DownloadsManager::resolveUniqueDestinationPath(dlDir, QStringLiteral("report.pdf"));
    check(p0 == QDir(dlDir).filePath(QStringLiteral("report.pdf"))
            && Ravel::DownloadsManager::isPathInsideDirectory(p0, dlDir),
        "DownloadsManager: resolves clean unique filename inside downloads dir");
    {
        QFile f(p0);
        check(f.open(QIODevice::WriteOnly), "DownloadsManager: created first collision fixture");
        f.write("one");
        f.close();
    }
    QString const p1 = Ravel::DownloadsManager::resolveUniqueDestinationPath(dlDir, QStringLiteral("report.pdf"));
    check(p1 == QDir(dlDir).filePath(QStringLiteral("report (1).pdf")),
        "DownloadsManager: deduplicates first collision as 'report (1).pdf'");
    {
        QFile f(p1);
        check(f.open(QIODevice::WriteOnly), "DownloadsManager: created second collision fixture");
        f.write("two");
        f.close();
    }
    QString const p2 = Ravel::DownloadsManager::resolveUniqueDestinationPath(dlDir, QStringLiteral("report.pdf"));
    check(p2 == QDir(dlDir).filePath(QStringLiteral("report (2).pdf")),
        "DownloadsManager: deduplicates second collision as 'report (2).pdf'");

    QString const siblingDir = tempDir.filePath(QStringLiteral("downloads-evil"));
    QDir().mkpath(siblingDir);
    QString const outsideFile = QDir(siblingDir).filePath(QStringLiteral("payload.sh"));
    {
        QFile f(outsideFile);
        check(f.open(QIODevice::WriteOnly), "DownloadsManager: created outside sibling file fixture");
        f.write("nope");
        f.close();
    }
    check(!Ravel::DownloadsManager::isPathInsideDirectory(outsideFile, dlDir),
        "DownloadsManager: rejects sibling prefix path outside downloads directory");
    check(!Ravel::DownloadsManager::isPathInsideDirectory(dlDir + QStringLiteral("/../downloads-evil/payload.sh"), dlDir),
        "DownloadsManager: rejects '..' path traversal outside downloads directory");

    // 3. State machine, untouched flag, open/reveal containment, cancel, clearCompleted
    Ravel::DownloadsManager mgr(/*standaloneForTesting=*/true);
    mgr.setDownloadsDirectoryForTesting(dlDir);
    QStringList openedPaths;
    mgr.setOpenUrlHandlerForTesting([&](QString const& path) {
        openedPaths.append(path);
        return true;
    });

    check(!mgr.hasUntouched() && mgr.activeCount() == 0 && mgr.items().isEmpty(),
        "DownloadsManager: starts clean with no active or untouched items");

    QString const id1 = mgr.upsertDownloadForTesting(
        QStringLiteral("dl-1"),
        QStringLiteral("report.pdf"),
        QStringLiteral("https://example.com/report.pdf"),
        p0,
        50,
        100,
        QStringLiteral("downloading"));
    check(mgr.activeCount() == 1 && mgr.hasUntouched(),
        "DownloadsManager: active download increments activeCount and sets hasUntouched");

    mgr.markAllTouched();
    check(!mgr.hasUntouched() && mgr.activeCount() == 1,
        "DownloadsManager: markAllTouched clears hasUntouched while keeping activeCount");

    check(!mgr.openDownload(id1), "DownloadsManager: refuses to open incomplete download");

    mgr.upsertDownloadForTesting(
        id1,
        QStringLiteral("report.pdf"),
        QStringLiteral("https://example.com/report.pdf"),
        p0,
        100,
        100,
        QStringLiteral("completed"));
    check(mgr.activeCount() == 0 && mgr.openDownload(id1) && openedPaths.size() == 1,
        "DownloadsManager: opens completed download strictly inside downloads dir");
    check(mgr.revealDownload(id1) && openedPaths.size() == 2,
        "DownloadsManager: reveals containing folder strictly inside downloads dir");

    // Escaped path must NEVER be opened or revealed!
    QString const evilId = mgr.upsertDownloadForTesting(
        QStringLiteral("dl-evil"),
        QStringLiteral("payload.sh"),
        QStringLiteral("https://evil.example/payload.sh"),
        outsideFile,
        4,
        4,
        QStringLiteral("completed"));
    check(!mgr.openDownload(evilId) && !mgr.revealDownload(evilId),
        "DownloadsManager: refuses to open or reveal files outside downloads directory");

    // RAV-497 (L4-06 / L4-80 / PREFIX-08 / L4-113): filename edge-cases, collision cap,
    // symlink reveal containment, and dangerous-file 1-click open guard.
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral(". .bashrc")) == QStringLiteral("bashrc"),
        "DownloadsManager: fixed-point leading dot+space stripping prevents hidden dotfiles");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral(".\u2000.bashrc")) == QStringLiteral("bashrc"),
        "DownloadsManager: fixed-point leading dot+Unicode space stripping prevents hidden dotfiles");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("payload.sh.")) == QStringLiteral("payload.sh"),
        "DownloadsManager: strips trailing dots to prevent extension confusion");
    check(Ravel::DownloadsManager::sanitizeFilename(QStringLiteral("invoice_\u202Efdp.sh")) == QStringLiteral("invoice_fdp.sh"),
        "DownloadsManager: strips BiDi RLO from filenames");
    {
        QTemporaryDir collDir;
        QString const pctName = QStringLiteral("%3").repeated(9) + QStringLiteral(".txt");
        QString const first = Ravel::DownloadsManager::resolveUniqueDestinationPath(collDir.path(), pctName);
        {
            QFile f(first);
            check(f.open(QIODevice::WriteOnly), "DownloadsManager: created %3 collision seed");
            f.write("a");
        }
        QString const second = Ravel::DownloadsManager::resolveUniqueDestinationPath(collDir.path(), pctName);
        QString const secondName = QFileInfo(second).fileName();
        check(secondName.contains(QStringLiteral(" (1).txt")) && QFile::encodeName(secondName).size() <= 255
                && secondName.startsWith(QStringLiteral("%3%3%3%3%3%3%3%3%3")),
            "DownloadsManager: single-pass collision naming never expands %3 placeholders and caps <= 255 bytes");
    }
    {
        QString const symPath = QDir(dlDir).filePath(QStringLiteral("escape-link.txt"));
        QFile::link(outsideFile, symPath);
        QString const symId = mgr.upsertDownloadForTesting(
            QStringLiteral("dl-sym"),
            QStringLiteral("escape-link.txt"),
            QStringLiteral("https://evil.example/escape-link.txt"),
            symPath,
            4,
            4,
            QStringLiteral("completed"));
        check(!mgr.openDownload(symId) && !mgr.revealDownload(symId),
            "DownloadsManager: refuses open and reveal on symlink escaping downloads directory");
    }
    {
        // L4-113: Dangerous extensions + extensionless ELF / #! / [Desktop Entry] / MZ magic bytes
        // must NEVER be directly passed to HostEnvironment::openUrl() via openDownload().
        struct DangerCase {
            QString filename;
            QByteArray content;
        };
        QVector<DangerCase> const cases = {
            { QStringLiteral("evil.desktop"), QByteArrayLiteral("[Desktop Entry]\nType=Application\nExec=id\n") },
            { QStringLiteral("run.sh"), QByteArrayLiteral("#!/bin/sh\nid\n") },
            { QStringLiteral("app.AppImage"), QByteArrayLiteral("plain") },
            { QStringLiteral("phish.html"), QByteArrayLiteral("<h1>hi</h1>") },
            { QStringLiteral("xss.svg"), QByteArrayLiteral("<svg/>") },
            { QStringLiteral("dropper.exe"), QByteArrayLiteral("plain") },
            { QStringLiteral("tool.jar"), QByteArrayLiteral("plain") },
            { QStringLiteral("extensionless_elf"), QByteArray("\x7f""ELF\x02\x01\x01\x00", 8) },
            { QStringLiteral("extensionless_script"), QByteArrayLiteral("#!/usr/bin/env bash\necho pwn\n") },
            { QStringLiteral("disguised.txt"), QByteArray("\x7f""ELF\x02\x01\x01\x00", 8) },
            { QStringLiteral("desktop_no_ext"), QByteArrayLiteral("  [Desktop Entry]\nType=Application\n") },
            // Explicit MZ PE fixture + extensionless active HTML/SVG payloads + mixed-case & compound names
            { QStringLiteral("pe_no_ext"), QByteArray("MZ\x90\x00\x03\x00\x00\x00", 8) },
            { QStringLiteral("html_no_ext"), QByteArrayLiteral("<!DOCTYPE html><html><body><script>alert(1)</script></body></html>") },
            { QStringLiteral("script_no_ext"), QByteArrayLiteral("  <script>alert(1)</script>") },
            { QStringLiteral("svg_no_ext"), QByteArrayLiteral("<svg xmlns=\"http://www.w3.org/2000/svg\" onload=\"alert(1)\"/>") },
            { QStringLiteral("xml_svg_no_ext"), QByteArrayLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<svg xmlns=\"http://www.w3.org/2000/svg\"/>") },
            { QStringLiteral("Payload.DeSkToP"), QByteArrayLiteral("plain") },
            { QStringLiteral("Script.SH"), QByteArrayLiteral("plain") },
            { QStringLiteral("invoice.pdf.desktop"), QByteArrayLiteral("plain") },
            { QStringLiteral("archive.tar.sh"), QByteArrayLiteral("plain") },
        };
        for (int i = 0; i < cases.size(); ++i) {
            QString const path = QDir(dlDir).filePath(cases.at(i).filename);
            QFile f(path);
            check(f.open(QIODevice::WriteOnly), "DownloadsManager: created L4-113 dangerous fixture");
            f.write(cases.at(i).content);
            f.close();
            check(Ravel::DownloadsManager::classifyDownloadFile(path) == Ravel::DownloadsManager::FileSafety::Dangerous
                    && Ravel::DownloadsManager::isDangerousDownloadFile(path),
                "DownloadsManager: classifyDownloadFile detects dangerous extension or magic bytes");
            QString const dId = mgr.upsertDownloadForTesting(
                QStringLiteral("dl-danger-%1").arg(i),
                cases.at(i).filename,
                QStringLiteral("https://evil.example/") + cases.at(i).filename,
                path,
                cases.at(i).content.size(),
                cases.at(i).content.size(),
                QStringLiteral("completed"));
            QStringList beforeOpened = openedPaths;
            bool const opened = mgr.openDownload(dId);
            bool launchedFileDirectly = false;
            for (qsizetype j = beforeOpened.size(); j < openedPaths.size(); ++j) {
                if (QFileInfo(openedPaths.at(j)).canonicalFilePath() == QFileInfo(path).canonicalFilePath())
                    launchedFileDirectly = true;
            }
            check(!opened && !launchedFileDirectly,
                "DownloadsManager (L4-113): openDownload refuses 1-click launch of dangerous file and never passes file to openUrl");
        }
        // Safe controls: PDF, PNG, ZIP, plain text, AND genuinely empty regular file (0 bytes)
        QVector<DangerCase> const safeControls = {
            { QStringLiteral("safe_doc.pdf"), QByteArrayLiteral("%PDF-1.7\n1 0 obj\n<<>>\nendobj\n") },
            { QStringLiteral("safe_img.png"), QByteArray("\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR", 16) },
            { QStringLiteral("safe_arc.zip"), QByteArray("PK\x03\x04\x14\x00\x00\x00", 8) },
            { QStringLiteral("safe_notes.txt"), QByteArrayLiteral("Hello plain text document.\n") },
            { QStringLiteral("empty_regular.txt"), QByteArray() },
        };
        for (int i = 0; i < safeControls.size(); ++i) {
            QString const path = QDir(dlDir).filePath(safeControls.at(i).filename);
            QFile f(path);
            check(f.open(QIODevice::WriteOnly), "DownloadsManager: created safe control fixture");
            if (!safeControls.at(i).content.isEmpty())
                f.write(safeControls.at(i).content);
            f.close();
            check(Ravel::DownloadsManager::classifyDownloadFile(path) == Ravel::DownloadsManager::FileSafety::Safe
                    && !Ravel::DownloadsManager::isDangerousDownloadFile(path),
                "DownloadsManager (UI-05): safe regular file (including empty file) classified Safe");
            QString const sId = mgr.upsertDownloadForTesting(
                QStringLiteral("dl-safe-%1").arg(i),
                safeControls.at(i).filename,
                QStringLiteral("https://example.com/") + safeControls.at(i).filename,
                path,
                safeControls.at(i).content.size(),
                safeControls.at(i).content.size(),
                QStringLiteral("completed"));
            check(mgr.openDownload(sId), "DownloadsManager (UI-05): safe control file opens cleanly");
        }
        // Inconclusive / fail-closed controls: missing file, unreadable file (I/O error), directory, and FIFO!
        QString const missingPath = QDir(dlDir).filePath(QStringLiteral("does-not-exist.txt"));
        check(Ravel::DownloadsManager::classifyDownloadFile(missingPath) == Ravel::DownloadsManager::FileSafety::Inconclusive
                && Ravel::DownloadsManager::isDangerousDownloadFile(missingPath),
            "DownloadsManager (UI-05): missing file is Inconclusive (distinct from empty file) and fails closed");
        QString const subDirPath = QDir(dlDir).filePath(QStringLiteral("not-a-regular-file"));
        QDir().mkpath(subDirPath);
        check(Ravel::DownloadsManager::classifyDownloadFile(subDirPath) == Ravel::DownloadsManager::FileSafety::Inconclusive
                && Ravel::DownloadsManager::isDangerousDownloadFile(subDirPath),
            "DownloadsManager (UI-05): directory is Inconclusive and fails closed");
        QString const fifoPath = QDir(dlDir).filePath(QStringLiteral("pipe.txt"));
        if (::mkfifo(QFile::encodeName(fifoPath).constData(), 0600) == 0) {
            check(Ravel::DownloadsManager::classifyDownloadFile(fifoPath) == Ravel::DownloadsManager::FileSafety::Inconclusive
                    && Ravel::DownloadsManager::isDangerousDownloadFile(fifoPath),
                "DownloadsManager (UI-05): FIFO is Inconclusive without blocking and fails closed");
            QString const fifoId = mgr.upsertDownloadForTesting(
                QStringLiteral("dl-fifo"),
                QStringLiteral("pipe.txt"),
                QStringLiteral("https://evil.example/pipe.txt"),
                fifoPath,
                1,
                1,
                QStringLiteral("completed"));
            check(!mgr.openDownload(fifoId), "DownloadsManager (UI-05): openDownload refuses FIFO");
        }
        if (::geteuid() != 0) {
            QString const unreadablePath = QDir(dlDir).filePath(QStringLiteral("unreadable.txt"));
            {
                QFile uf(unreadablePath);
                check(uf.open(QIODevice::WriteOnly), "DownloadsManager: created unreadable fixture");
                uf.write("secret");
            }
            ::chmod(QFile::encodeName(unreadablePath).constData(), 0000);
            check(Ravel::DownloadsManager::classifyDownloadFile(unreadablePath) == Ravel::DownloadsManager::FileSafety::Inconclusive
                    && Ravel::DownloadsManager::isDangerousDownloadFile(unreadablePath),
                "DownloadsManager (UI-05): unreadable file (EACCES) is Inconclusive and fails closed");
            QString const unId = mgr.upsertDownloadForTesting(
                QStringLiteral("dl-unreadable"),
                QStringLiteral("unreadable.txt"),
                QStringLiteral("https://evil.example/unreadable.txt"),
                unreadablePath,
                6,
                6,
                QStringLiteral("completed"));
            check(!mgr.openDownload(unId), "DownloadsManager (UI-05): openDownload refuses unreadable file");
            ::chmod(QFile::encodeName(unreadablePath).constData(), 0600);
        }
        // Name-only classifier used during in-progress updates never inspects CWD
        check(!Ravel::DownloadsManager::isDangerousFilename(QStringLiteral("notes.txt"))
                && Ravel::DownloadsManager::isDangerousFilename(QStringLiteral("Script.SH"))
                && Ravel::DownloadsManager::isDangerousFilename(QStringLiteral("invoice.pdf.desktop")),
            "DownloadsManager (UI-05): name-only classifier handles in-progress names without CWD file I/O");
        check(!Ravel::DownloadsManager::isDangerousDownloadFile(p0),
            "DownloadsManager (L4-113): benign report.pdf is not flagged dangerous");
        bool sawDangerousTrue = false;
        bool sawBenignFalse = false;
        for (QVariant const& v : mgr.items()) {
            QVariantMap const m = v.toMap();
            if (m.value(QStringLiteral("id")).toString() == QStringLiteral("dl-danger-0"))
                sawDangerousTrue = m.value(QStringLiteral("isDangerous")).toBool();
            if (m.value(QStringLiteral("id")).toString() == id1)
                sawBenignFalse = !m.value(QStringLiteral("isDangerous")).toBool();
        }
        check(sawDangerousTrue && sawBenignFalse,
            "DownloadsManager (L4-113): toVariantMap exposes isDangerous accurately");
    }

    QString const idActive = mgr.upsertDownloadForTesting(
        QStringLiteral("dl-2"),
        QStringLiteral("iso.img"),
        QStringLiteral("https://example.com/iso.img"),
        QDir(dlDir).filePath(QStringLiteral("iso.img")),
        10,
        100,
        QStringLiteral("downloading"));
    check(mgr.activeCount() == 1 && mgr.cancelDownload(idActive) && mgr.activeCount() == 0,
        "DownloadsManager: cancelDownload transitions active item to cancelled");

    mgr.clearCompleted();
    check(mgr.items().isEmpty(), "DownloadsManager: clearCompleted prunes all inactive items");

    // Should-Fix #5: Concurrent in-flight collision reservation prevents two simultaneous downloads from clobbering
    {
        QTemporaryDir concDir;
        Ravel::DownloadsManager concMgr(/*standaloneForTesting=*/true);
        concMgr.setDownloadsDirectoryForTesting(concDir.path());

        QString const r1 = concMgr.resolveDestinationForFilename(QStringLiteral("concurrent.bin"));
        QString const r2 = concMgr.resolveDestinationForFilename(QStringLiteral("concurrent.bin"));
        check(r1 == QDir(concDir.path()).filePath(QStringLiteral("concurrent.bin"))
                && r2 == QDir(concDir.path()).filePath(QStringLiteral("concurrent (1).bin"))
                && concMgr.reservedPathCountForTesting() == 2,
            "DownloadsManager: concurrent same-name downloads reserve distinct paths before files hit disk");

        // Finishing download 1 releases its reservation cleanly
        concMgr.syncFromNativeDownload(101, QStringLiteral("https://example.com/a"), r1, 10, 10, 1.0, QStringLiteral("completed"), {}, 1000);
        check(concMgr.reservedPathCountForTesting() == 1,
            "DownloadsManager: completing download releases its in-flight path reservation");
        concMgr.releaseReservedPath(r2);
        check(concMgr.reservedPathCountForTesting() == 0,
            "DownloadsManager: releaseReservedPath clears remaining reservation");
    }

    // Should-Fix #10: Rapid download_updated progress ticks coalesce to ~10 Hz while state changes emit immediately
    {
        QTemporaryDir coalDir;
        Ravel::DownloadsManager coalMgr(/*standaloneForTesting=*/true);
        coalMgr.setDownloadsDirectoryForTesting(coalDir.path());
        int signalCount = 0;
        QObject::connect(&coalMgr, &Ravel::DownloadsManager::downloadsChanged, [&]() { ++signalCount; });

        QString const dest = coalDir.filePath(QStringLiteral("big.iso"));
        // Initial add emits immediately (1)
        coalMgr.syncFromNativeDownload(501, QStringLiteral("https://example.com/big.iso"), dest, 0, 1000, 0.0, QStringLiteral("downloading"), {}, 1000);
        check(signalCount == 1, "DownloadsManager: new download emits downloadsChanged immediately");

        // 20 rapid progress ticks do NOT emit 20 times synchronously
        for (int i = 1; i <= 20; ++i) {
            coalMgr.syncFromNativeDownload(501, QStringLiteral("https://example.com/big.iso"), dest, i * 40, 1000, i * 0.04, QStringLiteral("downloading"), {}, 1000);
        }
        check(signalCount == 1, "DownloadsManager: rapid in-progress updates coalesce without synchronous signal storm");

        // After coalesce window (~130ms), timer flushes once
        QThread::msleep(130);
        QCoreApplication::processEvents();
        check(signalCount == 2, "DownloadsManager: coalesced progress timer emits once after ~100ms");

        // Terminal state transition (completed) emits immediately!
        coalMgr.syncFromNativeDownload(501, QStringLiteral("https://example.com/big.iso"), dest, 1000, 1000, 1.0, QStringLiteral("completed"), {}, 1000);
        check(signalCount == 3, "DownloadsManager: state transition to completed emits downloadsChanged immediately");
    }
}

void test_reopen_closed_tab()
{
    Ravel::TabManager tm;
    QString const wsWork = tm.createWorkspace(QStringLiteral("Work"), QStringLiteral("W"));
    tm.switchWorkspace(wsWork);
    QString const folderId = tm.createGroup(QStringLiteral("Docs"), /*isPinned=*/true);

    int const t1 = tm.createTabInGroup(folderId, QStringLiteral("https://docs.example/a"), true);
    int const t2 = tm.createTabInWorkspace(wsWork, QStringLiteral("https://news.example/b"), true);
    int const tSettings = tm.openSettings();
    int const tBlank = tm.createTab(QString(), true);

    check(tm.closedTabCount() == 0, "TabManager: closedTabCount starts at 0");

    // Closing internal or blank tabs MUST NOT pollute closed-tab stack
    tm.closeTab(tSettings);
    tm.closeTab(tBlank);
    check(tm.closedTabCount() == 0, "TabManager: closing internal and blank tabs does not push onto closed stack");

    tm.closeTab(t1);
    tm.closeTab(t2);
    check(tm.closedTabCount() == 2, "TabManager: closing two web tabs pushes both onto closed stack");

    // Reopen MRU (t2 first)
    int const reopened2 = tm.reopenLastClosedTab();
    check(reopened2 >= 0
            && tm.activeTabId() == reopened2
            && tm.activeUrl() == QStringLiteral("https://news.example/b")
            && tm.closedTabCount() == 1,
        "TabManager: reopenLastClosedTab restores most recently closed tab and activates it");

    // Switch back to default workspace -> reopenLastClosedTab MUST NOT cross Spaces into Work Space!
    // Work Space's closed tab stays preserved until the user switches back to Work Space (RAV-35 #bug-01a272dc-784b).
    tm.switchWorkspace(QStringLiteral("default"));
    int const crossSpaceAttempt = tm.reopenLastClosedTab();
    check(crossSpaceAttempt < 0
            && tm.activeWorkspaceId() == QStringLiteral("default")
            && tm.closedTabCount() == 1,
        "TabManager: reopenLastClosedTab stays strictly scoped to active Space and never yanks into another Space");

    // Switching back to Work Space reopens t1 with its pinned state and folder intact!
    tm.switchWorkspace(wsWork);
    int const reopened1 = tm.reopenLastClosedTab();
    auto const* restoredTab1 = tm.tabById(reopened1);
    check(restoredTab1 != nullptr
            && restoredTab1->url == QStringLiteral("https://docs.example/a")
            && restoredTab1->workspaceId == wsWork
            && restoredTab1->groupId == folderId
            && restoredTab1->isPinned
            && tm.activeWorkspaceId() == wsWork,
        "TabManager: reopenLastClosedTab restores pinned state and folder cleanly inside its own Space");

    // Deleted Space fallback: close a tab in a temporary Space, delete that Space, reopen -> lands in active Space!
    QString const wsTemp = tm.createWorkspace(QStringLiteral("Temp"), QStringLiteral("T"));
    tm.switchWorkspace(wsTemp);
    int const tTemp = tm.createTabInWorkspace(wsTemp, QStringLiteral("https://temp.example/x"), true);
    tm.closeTab(tTemp);
    tm.switchWorkspace(QStringLiteral("default"));
    tm.deleteWorkspace(wsTemp);
    int const reopenedTemp = tm.reopenLastClosedTab();
    auto const* restoredTemp = tm.tabById(reopenedTemp);
    check(restoredTemp != nullptr
            && restoredTemp->url == QStringLiteral("https://temp.example/x")
            && restoredTemp->workspaceId == QStringLiteral("default"),
        "TabManager: reopenLastClosedTab falls back to active Space when original Space was deleted");

    // Cap at kMaxClosedTabs (25)
    for (int i = 0; i < Ravel::TabManager::kMaxClosedTabs + 5; ++i) {
        int const id = tm.createTab(QStringLiteral("https://stack.example/%1").arg(i), true);
        tm.closeTab(id);
    }
    check(tm.closedTabCount() == Ravel::TabManager::kMaxClosedTabs,
        "TabManager: caps closed tab stack at 25 entries");

    // Must-Fix #1/#9: Closed-tab capture strips URL credentials and fragments
    tm.clearClosedTabsForTesting();
    int const credTab = tm.createTab(QStringLiteral("https://user:pass123@secret.example/oauth#access_token=xyz"), true);
    tm.closeTab(credTab);
    int const reopenedCred = tm.reopenLastClosedTab();
    check(reopenedCred >= 0
            && tm.activeUrl() == QStringLiteral("https://secret.example/oauth")
            && !tm.activeUrl().contains(QStringLiteral("pass123"))
            && !tm.activeUrl().contains(QStringLiteral("access_token")),
        "TabManager: closed-tab snapshot strips URL credentials and fragments");

    {
        Ravel::RavelConfig config(false);
        Ravel::TabManager spaces;
        spaces.setConfigForTesting(&config);
        Ravel::EssentialsModel model;
        model.setTabManager(&spaces);
        QString const shared = spaces.activeWorkspaceId();
        int const mail = spaces.createTab("https://mail.example/", true);
        spaces.setTabEssential(mail, true);
        QString const personal = spaces.createWorkspace("Private");
        config.setSpaceLoginsMode(personal, "sandboxed");
        spaces.switchWorkspace(personal);
        int const page = spaces.createTabInWorkspace(personal, "https://personal.example/", false);
        check(spaces.duplicateTab(mail) == -1 && !spaces.activateTab(mail),
            "An off-screen Shared Essential cannot open or duplicate into a Private Space");
        auto const groupsBefore = spaces.groups().size();
        check(spaces.addTabToNewGroup(mail, "Pending").isEmpty() && spaces.groups().size() == groupsBefore
                && spaces.tabById(mail)->isEssential,
            "A pending promotion or demotion must not detach the Essential or create a folder");
        spaces.setTabEssential(page, true);
        check(model.rowCount() == 0 && spaces.tabById(page) && !spaces.tabById(page)->isEssential,
            "Sandboxed Spaces hide Shared Essentials and require approval before sharing a tab");
        spaces.setTabEssential(page, true, true);
        spaces.switchWorkspace(shared);
        check(model.rowCount() == 2 && spaces.tabById(page)->workspaceId == shared && !spaces.tabById(page)->isLoaded,
            "Confirmed promotion unloads the page and assigns it to the Shared Space");
    }

    // RAV-35 (#bug-01a272dc-ba6e): Essential Stack close + Ctrl+Shift+T restores tab back into its original stack
    // (both 3->2->3 surviving stack AND 2->1->2 dissolved stack!) without creating a standalone Essential tile!
    {
        Ravel::TabManager essTm;
        int const e1 = essTm.createTab(QStringLiteral("https://www.amazon.com/"), true);
        int const e2 = essTm.createTab(QStringLiteral("https://mail.google.com/"), false);
        int const e3 = essTm.createTab(QStringLiteral("https://calendar.google.com/"), false);
        essTm.setTabEssential(e1, true);
        essTm.setTabEssential(e2, true);
        essTm.setTabEssential(e3, true);
        QString const stackId = essTm.stackTabs(e1, e2);
        essTm.stackTabs(e1, e3);
        essTm.renameStack(stackId, QStringLiteral("Shopping & Mail"));
        check(essTm.essentialSlots().size() == 1
                && essTm.stackById(stackId) != nullptr
                && essTm.stackById(stackId)->memberTabIds.size() == 3,
            "RAV-35 Essential Stack: 3-member Essential Stack occupies 1 slot");

        // Close middle tab (3 -> 2), then reopen -> restores back into stackId (2 -> 3), STILL 1 slot!
        essTm.closeTab(e2);
        check(essTm.stackById(stackId) != nullptr
                && essTm.stackById(stackId)->memberTabIds.size() == 2
                && essTm.essentialSlots().size() == 1,
            "RAV-35 Essential Stack: closing 1 of 3 members drops stack count to 2");
        int const reopenedE2 = essTm.reopenLastClosedTab();
        auto const* reopenedTab = essTm.tabById(reopenedE2);
        auto const* stackAfter = essTm.stackById(stackId);
        check(reopenedTab != nullptr
                && reopenedTab->isEssential
                && reopenedTab->stackId == stackId
                && stackAfter != nullptr
                && stackAfter->memberTabIds.size() == 3
                && stackAfter->memberTabIds.at(1) == reopenedE2
                && essTm.essentialSlots().size() == 1,
            "RAV-35 (#bug-01a272dc-ba6e): Ctrl+Shift+T restores closed Essential Stack member right back into its 3-member stack (not standalone tile)");

        // 2-member stack dissolved on close -> Ctrl+Shift+T re-stacks with surviving sibling & preserves stack name!
        essTm.closeTab(e3);
        essTm.clearClosedTabsForTesting();
        essTm.closeTab(reopenedE2);
        check(essTm.stacks().isEmpty() && essTm.essentialSlots().size() == 1,
            "RAV-35 Essential Stack: closing 2nd of 2 dissolves stack leaving 1 surviving Essential tile");
        int const recreatedMember = essTm.reopenLastClosedTab();
        auto const* recTab = essTm.tabById(recreatedMember);
        auto const* recStack = recTab ? essTm.stackById(recTab->stackId) : nullptr;
        check(recTab != nullptr
                && recTab->isEssential
                && recStack != nullptr
                && recStack->memberTabIds.size() == 2
                && recStack->name == QStringLiteral("Shopping & Mail")
                && essTm.essentialSlots().size() == 1,
            "RAV-35 (#bug-01a272dc-ba6e): Ctrl+Shift+T re-forms dissolved 2-member Essential Stack with its surviving sibling and original name");
    }
}

void test_site_prefs_zoom()
{
    QTemporaryDir tempDir;
    check(tempDir.isValid(), "SitePrefsStore zoom: created isolated temp directory");
    QString const prefsPath = tempDir.filePath(QStringLiteral("ravel/site-prefs.json"));

    Ravel::SitePrefsStore writer;
    writer.setPrefsPathForTesting(prefsPath);
    writer.setPersistenceEnabled(true);

    check(std::abs(writer.zoomForUrl(QStringLiteral("https://example.com/a")) - 1.0) < 0.001,
        "SitePrefsStore zoom: defaults to 1.0 for unknown host");

    writer.setZoomForUrl(QStringLiteral("https://www.example.com/path"), 1.25);
    check(std::abs(writer.zoomForUrl(QStringLiteral("https://example.com/other")) - 1.25) < 0.001,
        "SitePrefsStore zoom: normalizes www. host and shares per-host zoom across paths");

    check(writer.zoomForUrlInSession(QStringLiteral("https://example.com/"), true) == 1.0,
        "Private zoom never inherits a Shared preference");
    writer.setZoomForUrl(QStringLiteral("https://high.example/"), 9.5);
    writer.setZoomForUrl(QStringLiteral("https://low.example/"), 0.1);
    check(std::abs(writer.zoomForUrl(QStringLiteral("https://high.example/")) - 3.0) < 0.001
            && std::abs(writer.zoomForUrl(QStringLiteral("https://low.example/")) - 0.5) < 0.001,
        "SitePrefsStore zoom: clamps persisted zoom strictly to [0.50, 3.00]");

    check(writer.saveNow(), "SitePrefsStore zoom: persists per-host zoom atomically");

    Ravel::SitePrefsStore reader;
    reader.setPrefsPathForTesting(prefsPath);
    reader.setPersistenceEnabled(true);
    check(reader.load()
            && std::abs(reader.zoomForUrl(QStringLiteral("https://example.com/")) - 1.25) < 0.001
            && std::abs(reader.zoomForUrl(QStringLiteral("https://high.example/")) - 3.0) < 0.001
            && std::abs(reader.zoomForUrl(QStringLiteral("https://low.example/")) - 0.5) < 0.001,
        "SitePrefsStore zoom: reloads persisted per-host zoom levels cleanly");

    // Resetting to 1.0 prunes the stored entry
    reader.setZoomForUrl(QStringLiteral("https://example.com/"), 1.0);
    check(std::abs(reader.zoomForUrl(QStringLiteral("https://example.com/")) - 1.0) < 0.001
            && !reader.sitePref(QStringLiteral("example.com"), QStringLiteral("zoom")).isValid(),
        "SitePrefsStore zoom: resetting to 1.0 prunes stored zoom key");

    // Should-Fix #12: Navigating from zoomed host to hostless URL (file:// / ravel://) resets zoom to 1.0
    {
        Ravel::TabManager tm;
        Ravel::SitePrefsStore zoomPrefs;
        zoomPrefs.setTabManager(&tm);
        zoomPrefs.setZoomForUrl(QStringLiteral("https://zoomed.example/"), 1.35);

        int const tid = tm.createTab(QStringLiteral("https://zoomed.example/page"), true);
        Ravel::RavelWebViewItem view;
        tm.attachWebView(tid, &view);
        emit view.loadFinished(QStringLiteral("https://zoomed.example/page"));
        check(std::abs(view.zoomLevel() - 1.35) < 0.01,
            "SitePrefsStore zoom: auto-applies saved host zoom on loadFinished");

        emit view.loadFinished(QStringLiteral("file:///tmp/local.html"));
        check(std::abs(view.zoomLevel() - 1.0) < 0.01,
            "SitePrefsStore zoom: resets zoom to 1.0 when navigating from zoomed host to hostless file:// URL");
        tm.detachWebView(tid, &view);
    }

    // RAV-116: Private zoom stays in memory (never written to site-prefs.json) and resets on privateSessionReset.
    {
        QTemporaryDir privDir;
        QString const privPath = privDir.filePath(QStringLiteral("ravel/site-prefs.json"));
        Ravel::TabManager tm;
        Ravel::SitePrefsStore zoomPrefs;
        zoomPrefs.setPrefsPathForTesting(privPath);
        zoomPrefs.setPersistenceEnabled(true);
        zoomPrefs.setTabManager(&tm);

        zoomPrefs.setZoomForUrlInSession(QStringLiteral("https://priv.example/page"), 1.35, /*isPrivate=*/true);
        check(std::abs(zoomPrefs.zoomForUrl(QStringLiteral("https://priv.example/page")) - 1.0) < 0.001
                && std::abs(zoomPrefs.zoomForUrlInSession(QStringLiteral("https://priv.example/page"), true) - 1.35) < 0.001,
            "RAV-116: private zoom stays isolated from normal site prefs");
        check(zoomPrefs.saveNow(), "RAV-116: saveNow writes normal site prefs");
        Ravel::SitePrefsStore reloader;
        reloader.setPrefsPathForTesting(privPath);
        reloader.setPersistenceEnabled(true);
        reloader.load();
        check(std::abs(reloader.zoomForUrl(QStringLiteral("https://priv.example/page")) - 1.0) < 0.001,
            "RAV-116: private zoom is never written to site-prefs.json");
        emit tm.privateSessionReset();
        check(std::abs(zoomPrefs.zoomForUrlInSession(QStringLiteral("https://priv.example/page"), true) - 1.0) < 0.001,
            "RAV-116: privateSessionReset clears in-memory private zoom");
    }

    // RAV-116: Two tabs on the same site (www. + bare host) stay in sync; another site is unaffected.
    {
        Ravel::TabManager tm;
        Ravel::SitePrefsStore zoomPrefs;
        zoomPrefs.setTabManager(&tm);

        int const t1 = tm.createTab(QStringLiteral("https://www.sync.example/a"), true);
        int const t2 = tm.createTab(QStringLiteral("https://sync.example/b"), false);
        int const t3 = tm.createTab(QStringLiteral("https://other.example/c"), false);
        Ravel::RavelWebViewItem v1, v2, v3;
        tm.attachWebView(t1, &v1);
        tm.attachWebView(t2, &v2);
        tm.attachWebView(t3, &v3);
        tm.setTabUrlForTesting(t1, QStringLiteral("https://www.sync.example/a"));
        tm.setTabUrlForTesting(t2, QStringLiteral("https://sync.example/b"));
        tm.setTabUrlForTesting(t3, QStringLiteral("https://other.example/c"));
        v1.setPendingUrlForNavigationRaceTesting(QStringLiteral("https://www.sync.example/a"));
        v2.setPendingUrlForNavigationRaceTesting(QStringLiteral("https://sync.example/b"));
        v3.setPendingUrlForNavigationRaceTesting(QStringLiteral("https://other.example/c"));

        v1.setZoomLevel(1.25, QStringLiteral("shortcut"));
        check(std::abs(v1.zoomLevel() - 1.25) < 0.01
                && std::abs(v2.zoomLevel() - 1.25) < 0.01
                && std::abs(tm.tabZoomLevel(t2) - 1.25) < 0.01
                && std::abs(v3.zoomLevel() - 1.0) < 0.01,
            "RAV-116: zooming one tab syncs sibling tabs of the same site and leaves other sites alone");

        tm.detachWebView(t1, &v1);
        tm.detachWebView(t2, &v2);
        tm.detachWebView(t3, &v3);
    }

    // RAV-116 (S3): Unloaded tabs created or restored on a zoomed site immediately expose saved zoom in TabManager.
    {
        Ravel::TabManager tm;
        Ravel::SitePrefsStore zoomPrefs;
        zoomPrefs.setZoomForUrl(QStringLiteral("https://unloaded.example/"), 1.35);
        zoomPrefs.setTabManager(&tm);

        int const createdId = tm.createTab(QStringLiteral("https://unloaded.example/article"), false);
        double createdRoleZoom = 0.0;
        for (int r = 0; r < tm.rowCount(); ++r) {
            QModelIndex const idx = tm.index(r, 0);
            if (tm.data(idx, Ravel::TabManager::TabIdRole).toInt() == createdId) {
                createdRoleZoom = tm.data(idx, Ravel::TabManager::ZoomLevelRole).toDouble();
                break;
            }
        }
        check(std::abs(tm.tabZoomLevel(createdId) - 1.35) < 0.01
                && std::abs(createdRoleZoom - 1.35) < 0.01,
            "RAV-116 (S3): newly created unloaded tab gets saved site zoom immediately");

        QJsonObject ws;
        ws.insert(QStringLiteral("id"), QStringLiteral("ws-zoom-restore"));
        ws.insert(QStringLiteral("name"), QStringLiteral("Main"));
        QJsonArray workspaces;
        workspaces.append(ws);
        QJsonObject tabObj;
        tabObj.insert(QStringLiteral("id"), 42);
        tabObj.insert(QStringLiteral("url"), QStringLiteral("https://www.unloaded.example/restored"));
        tabObj.insert(QStringLiteral("title"), QStringLiteral("Restored Zoomed"));
        tabObj.insert(QStringLiteral("workspaceId"), QStringLiteral("ws-zoom-restore"));
        QJsonArray tabsArr;
        tabsArr.append(tabObj);
        QJsonObject root;
        root.insert(QStringLiteral("version"), 1);
        root.insert(QStringLiteral("activeWorkspaceId"), QStringLiteral("ws-zoom-restore"));
        root.insert(QStringLiteral("activeTabId"), 42);
        root.insert(QStringLiteral("workspaces"), workspaces);
        root.insert(QStringLiteral("tabs"), tabsArr);

        check(tm.restoreSessionFromJson(root, /*deferAllTabs=*/true),
            "RAV-116 (S3): restoreSessionFromJson succeeds for unloaded zoomed tab");
        double restoredRoleZoom = 0.0;
        for (int r = 0; r < tm.rowCount(); ++r) {
            QModelIndex const idx = tm.index(r, 0);
            if (tm.data(idx, Ravel::TabManager::TabIdRole).toInt() == 42) {
                restoredRoleZoom = tm.data(idx, Ravel::TabManager::ZoomLevelRole).toDouble();
                break;
            }
        }
        check(std::abs(tm.tabZoomLevel(42) - 1.35) < 0.01
                && std::abs(restoredRoleZoom - 1.35) < 0.01,
            "RAV-116 (S3): restored unloaded tab immediately exposes saved site zoom");
    }
}

void test_file_picker_filters()
{
    // Should-Fix #7: Multiple accepted extensions put combined "Supported files (...)" filter FIRST
    Web::HTML::FileFilter multi;
    multi.add_filter(Web::HTML::FileFilter::Extension { Ravel::utf16_string_from_qstring(QStringLiteral("pdf")) });
    multi.add_filter(Web::HTML::FileFilter::Extension { Ravel::utf16_string_from_qstring(QStringLiteral(".docx")) });
    QStringList const multiFilters = Ravel::RavelWebViewItem::buildFilePickerNameFilters(multi);
    check(multiFilters.size() == 4
            && multiFilters.at(0) == QStringLiteral("Supported files (*.pdf *.docx)")
            && multiFilters.at(1) == QStringLiteral("PDF Files (*.pdf)")
            && multiFilters.at(2) == QStringLiteral("DOCX Files (*.docx)")
            && multiFilters.at(3) == QStringLiteral("All files (*)"),
        "FilePicker: puts combined 'Supported files (*.pdf *.docx)' filter first for multi-type accept");

    // Single extension omits redundant combined line
    Web::HTML::FileFilter single;
    single.add_filter(Web::HTML::FileFilter::Extension { Ravel::utf16_string_from_qstring(QStringLiteral("txt")) });
    QStringList const singleFilters = Ravel::RavelWebViewItem::buildFilePickerNameFilters(single);
    check(singleFilters.size() == 2
            && singleFilters.at(0) == QStringLiteral("TXT Files (*.txt)")
            && singleFilters.at(1) == QStringLiteral("All files (*)"),
        "FilePicker: single extension produces clean individual filter + All files (*)");

    // Empty filter list falls back cleanly to All files (*)
    Web::HTML::FileFilter empty;
    QStringList const emptyFilters = Ravel::RavelWebViewItem::buildFilePickerNameFilters(empty);
    check(emptyFilters.size() == 1 && emptyFilters.at(0) == QStringLiteral("All files (*)"),
        "FilePicker: empty accept produces All files (*)");
}

void test_rav160_history_background_save()
{
    QTemporaryDir tempDir;
    QString const histPath = tempDir.filePath(QStringLiteral("ravel-bg/history.json"));
    QString const lastGoodPath = histPath + QStringLiteral(".last-good");

    Ravel::HistoryStore store(/*standaloneForTesting=*/true);
    store.setHistoryPathForTesting(histPath);
    store.setPersistenceEnabled(true);

    QString const fav = testPng;
    for (int i = 0; i < Ravel::HistoryStore::kMaxEntries; ++i) {
        store.recordVisit(
            QStringLiteral("https://h%1.example/post/%2").arg(i % 256).arg(i),
            QStringLiteral("Post %1").arg(i),
            fav,
            QStringLiteral("default"),
            1700010000000LL + i * 1000LL);
    }

    QElapsedTimer guiTimer;
    guiTimer.start();
    store.saveInBackground();
    qint64 const guiMs = guiTimer.elapsed();

    check(guiMs < 50,
        QStringLiteral("RAV-160: HistoryStore::saveInBackground() returns on GUI thread without blocking (took %1 ms)")
            .arg(guiMs)
            .toUtf8()
            .constData());
    check(store.waitForIdle(10000), "RAV-160: HistoryStore background write finishes cleanly");
    check(QFileInfo::exists(histPath) && QFileInfo::exists(lastGoodPath),
        "RAV-160: HistoryStore background write persists history.json and .last-good");

    Ravel::HistoryStore reloaded(/*standaloneForTesting=*/true);
    reloaded.setHistoryPathForTesting(histPath);
    reloaded.setPersistenceEnabled(true);
    check(reloaded.load() && reloaded.count() == Ravel::HistoryStore::kMaxEntries
            && reloaded.hostFaviconCount() == 256,
        "RAV-160: background-saved history.json reloads all 2,000 entries and 256 host favicons");

    // Ordering: an older in-flight background snapshot must NOT overwrite a newer saveNow()
    {
        QTemporaryDir raceDir;
        QString const racePath = raceDir.filePath(QStringLiteral("race/history.json"));
        Ravel::HistoryStore raceStore(/*standaloneForTesting=*/true);
        raceStore.setHistoryPathForTesting(racePath);
        raceStore.setPersistenceEnabled(true);
        raceStore.setWriteDelayMsForTesting(140);

        raceStore.recordVisit(QStringLiteral("https://old.example/1"), QStringLiteral("Old"), {}, QStringLiteral("default"), 1700020000000LL);
        raceStore.saveInBackground();
        // Give worker a moment to dequeue seq=1 and enter the simulated slow write window.
        QThread::msleep(25);
        raceStore.recordVisit(QStringLiteral("https://new.example/2"), QStringLiteral("New"), {}, QStringLiteral("default"), 1700020005000LL);
        check(raceStore.saveNow(), "RAV-160: newer saveNow() succeeds while older background write is in flight");
        check(raceStore.waitForIdle(5000), "RAV-160: older in-flight background write finishes cleanly");

        Ravel::HistoryStore checkNewer(/*standaloneForTesting=*/true);
        checkNewer.setHistoryPathForTesting(racePath);
        checkNewer.setPersistenceEnabled(true);
        check(checkNewer.load() && checkNewer.count() == 2
                && checkNewer.urlAt(0) == QStringLiteral("https://new.example/2"),
            "RAV-160: older in-flight background snapshot does not clobber newer saveNow()");

        // clearHistory() racing an older in-flight background snapshot must stay cleared on disk
        raceStore.recordVisit(QStringLiteral("https://stale.example/3"), QStringLiteral("Stale"), {}, QStringLiteral("default"), 1700020010000LL);
        raceStore.saveInBackground();
        QThread::msleep(25);
        raceStore.clearHistory();
        check(raceStore.saveNow(), "RAV-160: clearHistory() + saveNow() succeeds during in-flight write");
        check(raceStore.waitForIdle(5000), "RAV-160: stale write drains after clearHistory()");

        Ravel::HistoryStore checkCleared(/*standaloneForTesting=*/true);
        checkCleared.setHistoryPathForTesting(racePath);
        checkCleared.setPersistenceEnabled(true);
        check(checkCleared.load() && checkCleared.count() == 0,
            "RAV-160: clearHistory() stays empty on disk when racing an older background snapshot");

        // Failed background write re-marks m_dirty on the GUI thread so a retry can succeed
        raceStore.setWriteDelayMsForTesting(0);
        QString const blockerFile = raceDir.filePath(QStringLiteral("not-a-dir"));
        {
            QFile f(blockerFile);
            check(f.open(QIODevice::WriteOnly), "RAV-160: created regular file to simulate unwriteable parent dir");
            f.write("block");
        }
        raceStore.setHistoryPathForTesting(blockerFile + QStringLiteral("/history.json"));
        raceStore.recordVisit(QStringLiteral("https://retry.example/4"), QStringLiteral("Retry"), {}, QStringLiteral("default"), 1700020020000LL);
        raceStore.saveInBackground();
        check(raceStore.waitForIdle(5000), "RAV-160: failed background write settles cleanly");
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        check(raceStore.isDirtyForTesting(), "RAV-160: failed background write re-marks HistoryStore dirty for retry");
    }

    // shutdown() drains a queued background snapshot without dropping it
    {
        QTemporaryDir shutDir;
        QString const shutPath = shutDir.filePath(QStringLiteral("shut/history.json"));
        Ravel::HistoryStore shutStore(/*standaloneForTesting=*/true);
        shutStore.setHistoryPathForTesting(shutPath);
        shutStore.setPersistenceEnabled(true);
        shutStore.recordVisit(QStringLiteral("https://shut.example/1"), QStringLiteral("Shut"), {}, QStringLiteral("default"), 1700020030000LL);
        shutStore.saveInBackground();
        shutStore.shutdown();

        Ravel::HistoryStore checkShut(/*standaloneForTesting=*/true);
        checkShut.setHistoryPathForTesting(shutPath);
        checkShut.setPersistenceEnabled(true);
        check(checkShut.load() && checkShut.count() == 1
                && checkShut.urlAt(0) == QStringLiteral("https://shut.example/1"),
            "RAV-160: HistoryStore::shutdown() drains pending background snapshot before exiting");
    }
}

}

int main(int argc, char** argv)
{
    qputenv("RAVEL_NO_SESSION", "1");
    qputenv("RAVEL_TEST_SANDBOX", "1");
    QGuiApplication app(argc, argv);

    test_history_store();
    test_rav160_history_background_save();
    test_downloads_manager();
    test_reopen_closed_tab();
    test_site_prefs_zoom();
    test_file_picker_filters();

    if (g_failures > 0) {
        std::cerr << g_failures << " essentials unit test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all RAV-35 essentials unit tests passed\n";
    return 0;
}
