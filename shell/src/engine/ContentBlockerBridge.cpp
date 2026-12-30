#include "engine/ContentBlockerBridge.h"
#include "config/PrivateFolders.h"
#include "config/SafeFileRead.h"
#include "engine/EngineSettings.h"
#include "engine/StringUtils.h"

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <LibCore/System.h>
#include <LibWebView/Application.h>
#include <LibWebView/ContentBlocking.h>
#include <LibWebView/Settings.h>

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QStringList>

#include <array>
#include <atomic>
#include <ctime>
#include <fcntl.h>
#include <iostream>
#include <mutex>
#include <sys/stat.h>
#include <utility>
#include <vector>

namespace Ravel {

namespace {

std::atomic<bool> g_startupPolicyPending { false };
std::atomic<bool> g_startupPolicyAppliedAfterFirstFrame { false };

struct StartupPolicyListenerRegistry {
    std::mutex mutex;
    uint64_t nextId { 1 };
    std::vector<std::pair<uint64_t, ContentBlockerBridge::StartupPolicyReadyCallback>> listeners;
};

StartupPolicyListenerRegistry& startupPolicyListeners()
{
    static StartupPolicyListenerRegistry registry;
    return registry;
}

void notifyStartupPolicyReadyListeners()
{
    std::vector<ContentBlockerBridge::StartupPolicyReadyCallback> callbacks;
    {
        auto& reg = startupPolicyListeners();
        std::lock_guard<std::mutex> lock(reg.mutex);
        callbacks.reserve(reg.listeners.size());
        for (auto const& entry : reg.listeners)
            callbacks.push_back(entry.second);
    }
    for (auto const& cb : callbacks) {
        if (cb)
            cb();
    }
}

constexpr std::array<char const*, 3> kBundledListFiles = {
    "easyList.txt",
    "easyPrivacy.txt",
    "easyListCookie.txt",
};

bool hasAllBundledLists(QString const& dirPath)
{
    if (dirPath.isEmpty())
        return false;
    QDir const dir(dirPath);
    if (!dir.exists())
        return false;
    for (char const* fileName : kBundledListFiles) {
        QFileInfo const info(dir.filePath(QString::fromLatin1(fileName)));
        if (!info.exists() || !info.isFile() || info.isSymLink() || info.size() <= 0 || info.size() > 16 * 1024 * 1024)
            return false;
    }
    return true;
}

bool readBundledManifest(QString const& dirPath, QString& revOut, QDateTime& dateOut)
{
    revOut = QStringLiteral("bundled");
    dateOut = QDateTime();

    auto const manifest = readRegularFileUtf8(QDir(dirPath).filePath("manifest.json"), 16 * 1024 * 1024, { .noFollow = true });
    if (manifest.status != ReadFileStatus::Ok)
        return false;
    QJsonParseError err;
    QJsonDocument const doc = QJsonDocument::fromJson(manifest.rawBytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    QJsonObject const obj = doc.object();
    QString const rev = obj.value(QStringLiteral("rev")).toString().trimmed();
    if (!rev.isEmpty())
        revOut = rev;
    QString dateStr = obj.value(QStringLiteral("commit_date")).toString().trimmed();
    if (dateStr.isEmpty())
        dateStr = obj.value(QStringLiteral("date")).toString().trimmed();
    if (!dateStr.isEmpty()) {
        QDateTime const parsed = QDateTime::fromString(dateStr, Qt::ISODate);
        if (parsed.isValid())
            dateOut = parsed.toUTC();
    }
    return true;
}

QString readTextFileTrimmed(QString const& path)
{
    auto const read = readRegularFileUtf8(path, 16 * 1024 * 1024, { .noFollow = true });
    return read.status == ReadFileStatus::Ok ? read.content.trimmed() : QString();
}

bool writeBytesAtomically(QString const& dstPath, QByteArray const& bytes, QDateTime const& mtimeUtc)
{
    QSaveFile out(dstPath);
    if (!out.open(QIODevice::WriteOnly))
        return false;
    qint64 written = 0;
    while (written < bytes.size()) {
        qint64 const n = out.write(bytes.constData() + written, bytes.size() - written);
        if (n <= 0) {
            out.cancelWriting();
            return false;
        }
        written += n;
    }
    if (!out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return false;
    if (!out.commit())
        return false;

    if (mtimeUtc.isValid()) {
        qint64 const secs = mtimeUtc.toSecsSinceEpoch();
        if (secs > 0) {
            std::array<struct timespec, 2> times {};
            times[0].tv_sec = secs;
            times[1].tv_sec = secs;
            QByteArray const utf8 = dstPath.toUtf8();
            ::utimensat(AT_FDCWD, utf8.constData(), times.data(), AT_SYMLINK_NOFOLLOW);
        }
    }
    return true;
}

bool copyFileAtomically(QString const& srcPath, QString const& dstPath, QDateTime const& mtimeUtc)
{
    auto const read = readRegularFileUtf8(srcPath, 16 * 1024 * 1024, { .noFollow = true });
    return read.status == ReadFileStatus::Ok && !read.rawBytes.isEmpty() && writeBytesAtomically(dstPath, read.rawBytes, mtimeUtc);
}

}

QString ContentBlockerBridge::resolveBundledListsDir()
{
    QStringList candidates;

    QString const envDir = QString::fromLocal8Bit(qgetenv("RAVEL_CONTENT_BLOCKER_LISTS_DIR")).trimmed();
    if (!envDir.isEmpty())
        candidates.append(envDir);

    if (auto exe = Core::System::current_executable_path(); !exe.is_error()) {
        QFileInfo const exeInfo(qstring_from_ak_string(exe.value().view()));
        QDir const exeDir = exeInfo.dir();
        candidates.append(QDir(exeDir.filePath(QStringLiteral("../share/ravel/content-blocking"))).canonicalPath());
        candidates.append(QDir(exeDir.filePath(QStringLiteral("share/ravel/content-blocking"))).canonicalPath());
    }

    candidates.append(QStringLiteral("/usr/share/ravel/content-blocking"));
    candidates.append(QStringLiteral("/usr/local/share/ravel/content-blocking"));

    for (QString const& candidate : candidates) {
        if (hasAllBundledLists(candidate))
            return candidate;
    }
    return {};
}

bool ContentBlockerBridge::seedBundledListsFromDir(
    QString const& bundledDir,
    QString const& targetListsDir,
    bool updateListsDaily,
    bool* wroteAnyFileOut)
{
    if (wroteAnyFileOut)
        *wroteAnyFileOut = false;

    if (!hasAllBundledLists(bundledDir)) {
        std::cerr << "ravel-shell: warning: offline content-blocker lists not found (set RAVEL_CONTENT_BLOCKER_LISTS_DIR)\n";
        return false;
    }

    QString bundledRev;
    QDateTime bundledDate;
    if (!readBundledManifest(bundledDir, bundledRev, bundledDate))
        return false;

    QDir targetDir(targetListsDir);
    if (!makePrivateFolder(targetListsDir)) {
        std::cerr << "ravel-shell: warning: failed to create content blocker directory "
                  << targetListsDir.toStdString() << '\n';
        return false;
    }

    QString const revStampPath = targetDir.filePath(QStringLiteral(".ravel-bundled-rev"));
    if (QFileInfo(revStampPath).isSymLink())
        return false;
    QString const installedRev = readTextFileTrimmed(revStampPath);
    bool const revChanged = (installedRev != bundledRev);

    bool wroteAny = false;
    bool allOk = true;
    QDir const srcDir(bundledDir);
    for (char const* fileName : kBundledListFiles) {
        QString const name = QString::fromLatin1(fileName);
        QString const srcPath = srcDir.filePath(name);
        QString const dstPath = targetDir.filePath(name);
        QFileInfo const dstInfo(dstPath);
        if (dstInfo.isSymLink() || (dstInfo.exists() && !dstInfo.isFile())) {
            allOk = false;
            continue;
        }
        bool const dstPresent = dstInfo.exists() && dstInfo.size() > 0 && dstInfo.size() <= 16 * 1024 * 1024;

        bool shouldCopy = !dstPresent;
        if (!shouldCopy && revChanged) {
            if (!updateListsDaily) {
                shouldCopy = true;
            } else if (!bundledDate.isValid() || dstInfo.lastModified().toUTC() < bundledDate.toUTC()) {
                shouldCopy = true;
            }
        }

        if (shouldCopy) {
            if (!copyFileAtomically(srcPath, dstPath, bundledDate)) {
                std::cerr << "ravel-shell: warning: failed to seed block list " << dstPath.toStdString() << '\n';
                allOk = false;
            } else {
                wroteAny = true;
            }
        }
    }

    if (allOk && revChanged) {
        QByteArray const stampBytes = bundledRev.toUtf8() + '\n';
        allOk = writeBytesAtomically(revStampPath, stampBytes, QDateTime());
    }

    if (wroteAnyFileOut)
        *wroteAnyFileOut = wroteAny;
    return allOk;
}

bool ContentBlockerBridge::seedBundledLists(
    QString const& targetListsDir,
    bool updateListsDaily,
    bool* wroteAnyFileOut)
{
    return seedBundledListsFromDir(resolveBundledListsDir(), targetListsDir, updateListsDaily, wroteAnyFileOut);
}

ContentBlockerBridge::BlockedSummary ContentBlockerBridge::summarizeBlockedHosts(QList<QString> const& hosts)
{
    BlockedSummary summary;
    summary.pairCount = static_cast<int>(hosts.size());
    summary.capped = hosts.size() >= kUpstreamBlockedListCap;
    QSet<QString> unique;
    unique.reserve(hosts.size());
    for (QString const& host : hosts) {
        QString const trimmed = host.trimmed().toLower();
        if (!trimmed.isEmpty())
            unique.insert(trimmed);
    }
    summary.distinctSiteCount = static_cast<int>(unique.size());
    return summary;
}

ContentBlockerBridge::BlockedSummary ContentBlockerBridge::summarizeBlockedSnapshot(
    WebView::ContentBlockingSnapshot const& snapshot)
{
    QList<QString> hosts;
    hosts.reserve(static_cast<qsizetype>(snapshot.blocked_resources.size()));
    for (auto const& resource : snapshot.blocked_resources)
        hosts.append(qstring_from_ak_string(resource.host.bytes_as_string_view()));
    return summarizeBlockedHosts(hosts);
}

bool ContentBlockerBridge::applyPolicy(
    WebView::Application& app,
    RavelConfig::PrivacySettings const& policy)
{
    bool const enableAnyBlocking = policy.blockAdsAndTrackers || policy.hideCookiePopups;
    bool wroteAnyFile = false;
    bool listsReady = true;
    if (enableAnyBlocking) {
        QString const dataDir = qstring_from_ak_string(WebView::Application::profile().paths().data.view());
        QString const targetListsDir = QDir(dataDir).filePath(QStringLiteral("ContentBlocking/Lists"));
        listsReady = seedBundledLists(targetListsDir, policy.updateListsDaily, &wroteAnyFile);
        if (!listsReady)
            std::cerr << "ravel-shell: warning: some ads and trackers may not be blocked because the lists could not be loaded.\n";
    }

    JsonObject const current = EngineSettings::read(app.settings());
    JsonObject root = current;

    JsonObject backgroundNetworking;
    if (auto existing = root.get_object("backgroundNetworking"sv); existing.has_value())
        backgroundNetworking = *existing;
    JsonObject backgroundFeatures;
    if (auto existing = backgroundNetworking.get_object("features"sv); existing.has_value())
        backgroundFeatures = *existing;
    backgroundFeatures.set("contentBlockerSubscriptionUpdates"sv, policy.updateListsDaily);
    backgroundFeatures.set("updateChecks"sv, false);
    backgroundNetworking.set("enabled"sv, policy.updateListsDaily);
    backgroundNetworking.set("features"sv, move(backgroundFeatures));
    root.set("backgroundNetworking"sv, move(backgroundNetworking));

    JsonArray disabledSites;
    disabledSites.ensure_capacity(static_cast<size_t>(policy.allowedSites.size()));
    for (QString const& site : policy.allowedSites)
        disabledSites.must_append(ak_string_from_qstring(site));

    JsonObject contentBlockers;
    if (auto existing = root.get_object("contentBlockers"sv); existing.has_value())
        contentBlockers = *existing;

    // Every list Ladybird comes with is named here, also those that are off.
    JsonObject builtInLists;
    if (auto existing = contentBlockers.get_object("builtInLists"sv); existing.has_value()) {
        existing->for_each_member([&](String const& identifier, JsonValue const&) {
            bool listEnabled = false;
            if (identifier == "easyList"sv || identifier == "easyPrivacy"sv)
                listEnabled = policy.blockAdsAndTrackers;
            else if (identifier == "easyListCookie"sv)
                listEnabled = policy.hideCookiePopups;
            builtInLists.set(identifier, listEnabled);
        });
    }

    contentBlockers.set("enabled"sv, enableAnyBlocking);
    contentBlockers.set("disabledSites"sv, move(disabledSites));
    contentBlockers.set("builtInLists"sv, move(builtInLists));
    root.set("contentBlockers"sv, move(contentBlockers));

    if (wroteAnyFile && enableAnyBlocking && app.settings().content_blocker_enabled()) {
        JsonObject resetRoot = current;
        JsonObject resetCb;
        if (auto existingCb = resetRoot.get_object("contentBlockers"sv); existingCb.has_value())
            resetCb = *existingCb;
        resetCb.set("enabled"sv, false);
        resetCb.set("builtInLists"sv, JsonObject {});
        resetRoot.set("contentBlockers"sv, move(resetCb));
        EngineSettings::replace_unsaved(app.settings(), resetRoot);
    }

    EngineSettings::replace_unsaved(app.settings(), root);
    return listsReady;
}

bool ContentBlockerBridge::isStartupPolicyPending()
{
    return g_startupPolicyPending.load(std::memory_order_acquire);
}

void ContentBlockerBridge::setStartupPolicyPending(bool pending)
{
    bool const wasPending = g_startupPolicyPending.exchange(pending, std::memory_order_acq_rel);
    if (wasPending && !pending)
        notifyStartupPolicyReadyListeners();
}

bool ContentBlockerBridge::startupPolicyAppliedAfterFirstFrame()
{
    return g_startupPolicyAppliedAfterFirstFrame.load(std::memory_order_acquire);
}

void ContentBlockerBridge::markStartupPolicyAppliedAfterFirstFrame()
{
    g_startupPolicyAppliedAfterFirstFrame.store(true, std::memory_order_release);
}

void ContentBlockerBridge::resetStartupPolicyState()
{
    g_startupPolicyPending.store(false, std::memory_order_release);
    g_startupPolicyAppliedAfterFirstFrame.store(false, std::memory_order_release);
}

uint64_t ContentBlockerBridge::addStartupPolicyReadyListener(StartupPolicyReadyCallback callback)
{
    auto& reg = startupPolicyListeners();
    std::lock_guard<std::mutex> lock(reg.mutex);
    uint64_t const id = reg.nextId++;
    reg.listeners.emplace_back(id, std::move(callback));
    return id;
}

void ContentBlockerBridge::removeStartupPolicyReadyListener(uint64_t listenerId)
{
    if (listenerId == 0)
        return;
    auto& reg = startupPolicyListeners();
    std::lock_guard<std::mutex> lock(reg.mutex);
    reg.listeners.erase(
        std::remove_if(reg.listeners.begin(), reg.listeners.end(), [listenerId](auto const& entry) {
            return entry.first == listenerId;
        }),
        reg.listeners.end());
}

}
