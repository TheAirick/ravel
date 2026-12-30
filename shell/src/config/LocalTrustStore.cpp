#include "config/LocalTrustStore.h"
#include "config/PrivateFolders.h"
#include "config/StrictPath.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QUuid>
#include <mutex>

namespace Ravel {
namespace {
std::recursive_mutex trustMutex;
struct Request {
    QString group, key, file, text;
    QByteArray hash;
};
QMap<QString, Request> requests;
constexpr qint64 maxStateBytes = 1024 * 1024;

bool commit(QString const& path, QByteArray const& bytes, bool exclusive, bool remove)
{
    QFileInfo const info(path);
    if (path.contains(QChar::Null) || info.fileName().isEmpty() || !makePrivateFolder(info.absolutePath()))
        return false;
    int const parent = openDirectoryChain(info.absolutePath(), true);
    if (parent < 0)
        return false;
    int const dir = ::openat(parent, ".", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    ::close(parent);
    if (dir < 0)
        return false;
    auto closeDir = qScopeGuard([&] { ::close(dir); });
    struct stat st {};
    if (::fstat(dir, &st) || st.st_uid != ::geteuid())
        return false;
    if (!exclusive && info.dir().dirName() == "ravel" && ::fchmod(dir, 0700))
        return false;
    auto name = QFile::encodeName(info.fileName());
    if (::fstatat(dir, name.constData(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
        if (exclusive || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid())
            return false;
    } else if (errno != ENOENT) {
        return false;
    }
    if (remove)
        return ::unlinkat(dir, name.constData(), 0) == 0 || errno == ENOENT;
    auto temp = QByteArray(".pending-") + QUuid::createUuid().toByteArray(QUuid::Id128);
    int fd = ::openat(dir, temp.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    auto cleanup = qScopeGuard([&] { ::unlinkat(dir, temp.constData(), 0); });
    bool ok = ::fchmod(fd, 0600) == 0 && ::write(fd, bytes.constData(), bytes.size()) == bytes.size() && ::fsync(fd) == 0;
    if (::close(fd) != 0 || !ok)
        return false;
    int const rc = exclusive ? ::linkat(dir, temp.constData(), dir, name.constData(), 0)
                             : ::renameat(dir, temp.constData(), dir, name.constData());
    return rc == 0 && ::fsync(dir) == 0;
}

bool save(QJsonObject const& root)
{
    auto const bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
    return bytes.size() <= maxStateBytes && SafeStateFile::write(LocalTrustStore::path(), bytes);
}
}

bool SafeStateFile::write(QString const& path, QByteArray const& bytes, bool exclusive)
{
    return commit(path, bytes, exclusive, false);
}

bool SafeStateFile::remove(QString const& path)
{
    return commit(path, {}, false, true);
}

QString LocalTrustStore::path()
{
    auto state = qEnvironmentVariable("XDG_STATE_HOME");
    if (!state.startsWith('/'))
        state = QDir::homePath() + "/.local/state";
    return QDir(state).filePath("ravel/trust.json");
}

QByteArray LocalTrustStore::digest(QByteArray const& bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

ReadFileResult LocalTrustStore::read(QString const& path, qint64 limit, QString const& root)
{
    return readRegularFileUtf8(path, limit, { .noFollow = true, .requirePrivateOwner = true, .canonicalRoot = root });
}

bool LocalTrustStore::load(QJsonObject& root)
{
    std::lock_guard lock(trustMutex);
    root = {};
    auto const dir = QFileInfo(path()).absolutePath();
    auto const file = read(path(), maxStateBytes, dir);
    if (file.status == ReadFileStatus::NotFound) {
        root = { { "version", 1 }, { "chrome_qml_enabled", false }, { "approved", QJsonObject() } };
        auto const legacy = read(dir + "/rule-approvals.json", maxStateBytes, dir);
        if (legacy.status == ReadFileStatus::Ok) {
            auto old = QJsonDocument::fromJson(legacy.rawBytes).object();
            if (old.value("version").toInt() == 1 && old.value("approved").isArray()) {
                root.insert("approved", QJsonObject { { "rules_run", old.value("approved") } });
                return save(root);
            }
        }
        return true;
    }
    if (file.status != ReadFileStatus::Ok)
        return false;
    auto const obj = QJsonDocument::fromJson(file.rawBytes).object();
    // Reject newer schemas for both reads and writes.
    if (obj.value("version").toInt() != 1 || !obj.value("approved").isObject())
        return false;
    root = obj;
    return true;
}

bool LocalTrustStore::approved(QString const& group, QString const& key, QString const& file, QByteArray const& hash)
{
    QJsonObject root;
    if (hash.size() != 64 || !load(root) || (group == "chrome_qml" && !root.value("chrome_qml_enabled").toBool()))
        return false;
    auto const entries = root.value("approved").toObject().value(group);
    if (group == "automation")
        return entries.toObject().value("policy_sha256").toString() == QString::fromLatin1(hash);
    for (auto const& value : entries.toArray()) {
        auto const obj = value.toObject();
        if (obj.value("key") == key && obj.value("file") == file && obj.value("sha256") == QString::fromLatin1(hash))
            return true;
    }
    return false;
}

bool LocalTrustStore::approve(QString const& group, QString const& key, QString const& file, QByteArray const& hash)
{
    std::lock_guard lock(trustMutex);
    QJsonObject root;
    if (hash.size() != 64 || !load(root))
        return false;
    auto groups = root.value("approved").toObject();
    auto const now = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    if (group == "automation") {
        groups.insert(group, QJsonObject { { "policy_sha256", QString::fromLatin1(hash) }, { "approved_at", now } });
    } else {
        QJsonArray entries;
        for (auto const& value : groups.value(group).toArray()) {
            auto const obj = value.toObject();
            if (obj.value("key") != key || obj.value("file") != file)
                entries.append(obj);
        }
        entries.append(QJsonObject { { "key", key }, { "file", file }, { "sha256", QString::fromLatin1(hash) }, { "approved_at", now } });
        groups.insert(group, entries);
        if (group == "chrome_qml")
            root.insert("chrome_qml_enabled", true);
    }
    root.insert("approved", groups);
    if (!save(root))
        return false;
    requests.removeIf([&](auto const& it) {
        return it.value().group == group && it.value().key == key && it.value().file == file;
    });
    return true;
}

bool LocalTrustStore::check(QString const& group, QString const& key, QString const& file, QByteArray const& hash, QString const& explanation)
{
    std::lock_guard lock(trustMutex);
    bool const ok = approved(group, key, file, hash);
    for (auto const& request : std::as_const(requests)) {
        if (!ok && request.group == group && request.key == key && request.file == file && request.hash == hash)
            return false;
    }
    requests.removeIf([&](auto const& it) {
        return it.value().group == group && it.value().key == key && it.value().file == file;
    });
    if (!ok && requests.size() < 256)
        requests.insert(QUuid::createUuid().toString(), { group, key, file, explanation, hash });
    return ok;
}

void LocalTrustStore::retainConfigReviews(QStringList const& keys)
{
    std::lock_guard lock(trustMutex);
    requests.removeIf([&](auto const& it) {
        auto const& request = it.value();
        return request.file.isEmpty() && !keys.contains(request.group == "automation" ? request.group : request.key);
    });
}

QVariantList LocalTrustStore::pending()
{
    std::lock_guard lock(trustMutex);
    QVariantList result;
    for (auto it = requests.cbegin(); it != requests.cend(); ++it)
        result.append(QVariantMap { { "token", it.key() }, { "text", it->text },
            { "notice", it->group == "notices" }, { "group", it->group } });
    return result;
}

bool LocalTrustStore::accept(QString const& token)
{
    std::lock_guard lock(trustMutex);
    auto const request = requests.value(token);
    if (!request.file.isEmpty()) {
        // A stale Settings button must not authorize a later file.
        auto const current = read(request.file, 4 * 1024 * 1024, QFileInfo(request.file).absolutePath());
        if (current.status != ReadFileStatus::Ok || digest(current.rawBytes) != request.hash) {
            requests.remove(token);
            return false;
        }
    }
    if (!approve(request.group, request.key, request.file, request.hash))
        return false;
    requests.remove(token);
    return true;
}

bool LocalTrustStore::setRules(QJsonArray const& rules)
{
    std::lock_guard lock(trustMutex);
    QJsonObject root;
    if (!load(root))
        return false;
    auto groups = root.value("approved").toObject();
    groups.insert("rules_run", rules);
    root.insert("approved", groups);
    return save(root);
}

}
