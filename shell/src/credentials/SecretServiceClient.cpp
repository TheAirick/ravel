#include "credentials/SecretServiceClient.h"

#include "credentials/CredentialTypes.h"

#ifdef RAVEL_HAS_QT_DBUS
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusVariant>
#endif

#include <atomic>
#include <mutex>

namespace Ravel {

bool SecretServiceClient::isValidSecretServiceObjectPath(QString const& path)
{
    if (!path.startsWith(QStringLiteral("/org/freedesktop/secrets/")) || path.size() > 512)
        return false;
    if (path.contains(QStringLiteral("//")) || path.endsWith(QLatin1Char('/')))
        return false;
    for (QChar const ch : path) {
        ushort const u = ch.unicode();
        bool const ok = (u >= 'a' && u <= 'z')
            || (u >= 'A' && u <= 'Z')
            || (u >= '0' && u <= '9')
            || u == '_' || u == '/';
        if (!ok)
            return false;
    }
    return true;
}

namespace {

#ifdef RAVEL_HAS_QT_DBUS

// org.freedesktop.Secret `Secret` struct: (oayays).
struct DbusSecret {
    QDBusObjectPath session;
    QByteArray parameters;
    QByteArray value;
    QString contentType;
};

QDBusArgument& operator<<(QDBusArgument& arg, DbusSecret const& secret)
{
    arg.beginStructure();
    arg << secret.session << secret.parameters << secret.value << secret.contentType;
    arg.endStructure();
    return arg;
}

QDBusArgument const& operator>>(QDBusArgument const& arg, DbusSecret& secret)
{
    arg.beginStructure();
    arg >> secret.session >> secret.parameters >> secret.value >> secret.contentType;
    arg.endStructure();
    return arg;
}

}

}

Q_DECLARE_METATYPE(Ravel::DbusSecret)

namespace Ravel {

namespace {

void ensureSecretServiceDbusMetaTypes()
{
    static std::once_flag s_flag;
    std::call_once(s_flag, []() {
        qDBusRegisterMetaType<QMap<QString, QString>>();
        qDBusRegisterMetaType<DbusSecret>();
    });
}

struct ScopedPrivateSessionBus {
    QString connName;
    QDBusConnection bus;

    ScopedPrivateSessionBus()
        : connName(nextConnectionName())
        , bus(QDBusConnection::connectToBus(QDBusConnection::SessionBus, connName))
    {
    }

    ~ScopedPrivateSessionBus()
    {
        bus = QDBusConnection(QString());
        QDBusConnection::disconnectFromBus(connName);
    }

    bool isConnected() const { return bus.isConnected(); }

private:
    static QString nextConnectionName()
    {
        static std::atomic<quint64> s_seq { 0 };
        return QStringLiteral("ravel-secrets-%1").arg(++s_seq);
    }
};

QStringList unpackObjectPathArray(QVariant const& arg)
{
    QStringList out;
    if (!arg.canConvert<QDBusArgument>())
        return out;
    auto const dbusArg = arg.value<QDBusArgument>();
    dbusArg.beginArray();
    while (!dbusArg.atEnd()) {
        QDBusObjectPath path;
        dbusArg >> path;
        if (!path.path().isEmpty())
            out.append(path.path());
    }
    dbusArg.endArray();
    return out;
}

QMap<QString, QString> unpackStringMap(QVariant const& arg)
{
    QMap<QString, QString> out;
    if (!arg.canConvert<QDBusArgument>())
        return out;
    auto const dbusArg = arg.value<QDBusArgument>();
    dbusArg.beginMap();
    while (!dbusArg.atEnd()) {
        QString key;
        QString val;
        dbusArg.beginMapEntry();
        dbusArg >> key >> val;
        dbusArg.endMapEntry();
        if (!key.isEmpty())
            out.insert(key, val);
    }
    dbusArg.endMap();
    return out;
}

class QtDbusSecretServiceClient final : public SecretServiceClient {
    int const m_timeoutMs;

public:
    explicit QtDbusSecretServiceClient(int timeoutMs)
        : m_timeoutMs(timeoutMs)
    {
    }
    bool isServiceRegistered() override
    {
        ensureSecretServiceDbusMetaTypes();
        ScopedPrivateSessionBus scoped;
        if (!scoped.isConnected())
            return false;
        auto* iface = scoped.bus.interface();
        return iface && iface->isServiceRegistered(QStringLiteral("org.freedesktop.secrets"));
    }

    bool searchAllItemMetadata(QVector<SecretServiceItemMeta>& out, QString& errorOut) override
    {
        out.clear();
        errorOut.clear();
        ensureSecretServiceDbusMetaTypes();

        ScopedPrivateSessionBus scoped;
        if (!scoped.isConnected()) {
            errorOut = QStringLiteral("Linux Secret Store is not reachable.");
            return false;
        }

        // Metadata-only SearchItems({}) — NEVER invokes GetSecrets or GetSecret!
        QDBusMessage searchCall = QDBusMessage::createMethodCall(
            QStringLiteral("org.freedesktop.secrets"),
            QStringLiteral("/org/freedesktop/secrets"),
            QStringLiteral("org.freedesktop.Secret.Service"),
            QStringLiteral("SearchItems"));
        QMap<QString, QString> const emptyFilter;
        searchCall << QVariant::fromValue(emptyFilter);

        QDBusMessage const searchReply = scoped.bus.call(searchCall, QDBus::Block, m_timeoutMs);
        if (searchReply.type() == QDBusMessage::ErrorMessage) {
            errorOut = QStringLiteral("Could not query Linux Secret Store items.");
            return false;
        }
        if (searchReply.arguments().size() < 2)
            return true;

        QStringList const unlockedPaths = unpackObjectPathArray(searchReply.arguments().at(0));
        QStringList const lockedPaths = unpackObjectPathArray(searchReply.arguments().at(1));

        struct PathEntry {
            QString path;
            bool locked { false };
        };
        QVector<PathEntry> allPaths;
        allPaths.reserve(std::min<qsizetype>(kMaxIndexedItems, unlockedPaths.size() + lockedPaths.size()));
        for (QString const& p : unlockedPaths) {
            if (allPaths.size() >= kMaxIndexedItems)
                break;
            if (isValidSecretServiceObjectPath(p))
                allPaths.append({ p, false });
        }
        for (QString const& p : lockedPaths) {
            if (allPaths.size() >= kMaxIndexedItems)
                break;
            if (isValidSecretServiceObjectPath(p))
                allPaths.append({ p, true });
        }

        out.reserve(allPaths.size());
        for (PathEntry const& pe : allPaths) {
            QDBusMessage propCall = QDBusMessage::createMethodCall(
                QStringLiteral("org.freedesktop.secrets"),
                pe.path,
                QStringLiteral("org.freedesktop.DBus.Properties"),
                QStringLiteral("GetAll"));
            propCall << QStringLiteral("org.freedesktop.Secret.Item");

            QDBusMessage const propReply = scoped.bus.call(propCall, QDBus::Block, m_timeoutMs);
            if (propReply.type() == QDBusMessage::ErrorMessage || propReply.arguments().isEmpty())
                continue;

            QVariantMap const props = qdbus_cast<QVariantMap>(propReply.arguments().at(0));
            SecretServiceItemMeta meta;
            meta.objectPath = pe.path;
            meta.label = props.value(QStringLiteral("Label")).toString().trimmed();
            meta.locked = props.value(QStringLiteral("Locked"), pe.locked).toBool();
            meta.attributes = unpackStringMap(props.value(QStringLiteral("Attributes")));
            out.append(std::move(meta));
        }

        return true;
    }

    bool fetchSingleItemSecret(
        QString const& objectPath,
        QByteArray& secretOut,
        bool& wasLockedOut,
        QString& errorOut) override
    {
        secureWipeByteArray(secretOut);
        wasLockedOut = false;
        errorOut.clear();
        ensureSecretServiceDbusMetaTypes();

        if (!isValidSecretServiceObjectPath(objectPath)) {
            errorOut = QStringLiteral("Invalid Linux Secret Store item path.");
            return false;
        }

        ScopedPrivateSessionBus scoped;
        if (!scoped.isConnected()) {
            errorOut = QStringLiteral("Linux Secret Store is not reachable.");
            return false;
        }

        // Check Locked property cleanly before requesting the secret.
        {
            QDBusMessage lockCall = QDBusMessage::createMethodCall(
                QStringLiteral("org.freedesktop.secrets"),
                objectPath,
                QStringLiteral("org.freedesktop.DBus.Properties"),
                QStringLiteral("Get"));
            lockCall << QStringLiteral("org.freedesktop.Secret.Item") << QStringLiteral("Locked");
            QDBusMessage const lockReply = scoped.bus.call(lockCall, QDBus::Block, m_timeoutMs);
            if (lockReply.type() != QDBusMessage::ErrorMessage && !lockReply.arguments().isEmpty()) {
                QDBusVariant const v = lockReply.arguments().at(0).value<QDBusVariant>();
                if (v.variant().toBool()) {
                    wasLockedOut = true;
                    errorOut = QStringLiteral("Your Linux Secret Store is locked \u2014 unlock GNOME Keyring or KWallet and try again.");
                    return false;
                }
            }
        }

        // Open a plain Secret Service session for this single on-demand lookup.
        QDBusMessage openCall = QDBusMessage::createMethodCall(
            QStringLiteral("org.freedesktop.secrets"),
            QStringLiteral("/org/freedesktop/secrets"),
            QStringLiteral("org.freedesktop.Secret.Service"),
            QStringLiteral("OpenSession"));
        openCall << QStringLiteral("plain") << QVariant::fromValue(QDBusVariant(QString()));

        QDBusMessage const openReply = scoped.bus.call(openCall, QDBus::Block, m_timeoutMs);
        if (openReply.type() == QDBusMessage::ErrorMessage || openReply.arguments().size() < 2) {
            errorOut = QStringLiteral("Could not open a Linux Secret Store session.");
            return false;
        }

        QDBusObjectPath const sessionPath = openReply.arguments().at(1).value<QDBusObjectPath>();
        if (sessionPath.path().isEmpty()) {
            errorOut = QStringLiteral("Could not open a Linux Secret Store session.");
            return false;
        }

        struct SessionCloser {
            QDBusConnection& bus;
            QString path;
            ~SessionCloser()
            {
                if (path.isEmpty())
                    return;
                QDBusMessage closeCall = QDBusMessage::createMethodCall(
                    QStringLiteral("org.freedesktop.secrets"),
                    path,
                    QStringLiteral("org.freedesktop.Secret.Session"),
                    QStringLiteral("Close"));
                bus.call(closeCall, QDBus::Block, 500);
            }
        } sessionGuard { scoped.bus, sessionPath.path() };

        QDBusMessage getCall = QDBusMessage::createMethodCall(
            QStringLiteral("org.freedesktop.secrets"),
            objectPath,
            QStringLiteral("org.freedesktop.Secret.Item"),
            QStringLiteral("GetSecret"));
        getCall << QVariant::fromValue(sessionPath);

        QDBusMessage const getReply = scoped.bus.call(getCall, QDBus::Block, m_timeoutMs);
        if (getReply.type() == QDBusMessage::ErrorMessage || getReply.arguments().isEmpty()) {
            QString const errName = getReply.errorName();
            if (errName.contains(QStringLiteral("IsLocked"), Qt::CaseInsensitive)) {
                wasLockedOut = true;
                errorOut = QStringLiteral("Your Linux Secret Store is locked \u2014 unlock GNOME Keyring or KWallet and try again.");
            } else {
                errorOut = QStringLiteral("Could not retrieve secret from Linux Secret Store.");
            }
            return false;
        }

        // Unpack struct (o session, ay parameters, ay value, s content_type).
        QVariant const structArg = getReply.arguments().at(0);
        if (!structArg.canConvert<QDBusArgument>()) {
            errorOut = QStringLiteral("Unexpected response from Linux Secret Store.");
            return false;
        }
        auto const dbusArg = structArg.value<QDBusArgument>();
        QDBusObjectPath respSession;
        QByteArray params;
        QByteArray value;
        QString contentType;
        dbusArg.beginStructure();
        dbusArg >> respSession >> params >> value >> contentType;
        dbusArg.endStructure();
        secureWipeByteArray(params);

        if (value.isEmpty()) {
            errorOut = QStringLiteral("Selected Linux Secret Store entry is empty.");
            return false;
        }
        secretOut = std::move(value);
        secureWipeByteArray(value);
        return true;
    }

    SecretStoreStatus defaultKeyringStatus() override
    {
        ensureSecretServiceDbusMetaTypes();
        ScopedPrivateSessionBus scoped;
        QString path;
        return defaultKeyring(scoped, path);
    }

    SecretStoreStatus readOwnSecret(QMap<QString, QString> const& attributes, QByteArray& secretOut) override
    {
        secureWipeByteArray(secretOut);
        ensureSecretServiceDbusMetaTypes();
        ScopedPrivateSessionBus scoped;
        QStringList unlocked;
        QStringList locked;
        if (auto const status = findOwnItems(scoped, attributes, unlocked, locked); status != SecretStoreStatus::Ok)
            return status;
        if (unlocked.isEmpty()) {
            if (!locked.isEmpty())
                return SecretStoreStatus::Locked;
            // Some keyrings list nothing while they are locked, so an item that seems missing only
            // counts as missing once the default keyring is known to be open.
            QString path;
            auto const keyring = defaultKeyring(scoped, path);
            return keyring == SecretStoreStatus::Ok ? SecretStoreStatus::NotFound : keyring;
        }
        if (m_cancelled.load())
            return SecretStoreStatus::Failed;
        bool wasLocked = false;
        QString error;
        if (fetchSingleItemSecret(unlocked.first(), secretOut, wasLocked, error))
            return SecretStoreStatus::Ok;
        return wasLocked ? SecretStoreStatus::Locked : SecretStoreStatus::Failed;
    }

    SecretStoreStatus storeOwnSecret(
        QString const& label,
        QMap<QString, QString> const& attributes,
        QByteArray const& secret) override
    {
        if (!isOwnAttributes(attributes) || secret.isEmpty())
            return SecretStoreStatus::Failed;
        ensureSecretServiceDbusMetaTypes();
        ScopedPrivateSessionBus scoped;
        QString keyringPath;
        if (auto const status = defaultKeyring(scoped, keyringPath); status != SecretStoreStatus::Ok)
            return status;

        QDBusMessage reply;
        if (auto const status = call(scoped, kServicePath, QStringLiteral("org.freedesktop.Secret.Service"),
                QStringLiteral("OpenSession"),
                { QStringLiteral("plain"), QVariant::fromValue(QDBusVariant(QString())) }, reply);
            status != SecretStoreStatus::Ok)
            return status;
        QDBusObjectPath const session = reply.arguments().size() >= 2
            ? reply.arguments().at(1).value<QDBusObjectPath>()
            : QDBusObjectPath();
        if (session.path().isEmpty())
            return SecretStoreStatus::Failed;

        // The keyring closes the session when this private connection goes away.
        QVariantMap const properties {
            { QStringLiteral("org.freedesktop.Secret.Item.Label"), label },
            { QStringLiteral("org.freedesktop.Secret.Item.Attributes"), QVariant::fromValue(attributes) },
        };
        DbusSecret const payload { session, {}, secret, QStringLiteral("text/plain; charset=utf8") };
        if (auto const status = call(scoped, keyringPath, QStringLiteral("org.freedesktop.Secret.Collection"),
                QStringLiteral("CreateItem"),
                { properties, QVariant::fromValue(payload), true }, reply);
            status != SecretStoreStatus::Ok)
            return status;
        if (reply.arguments().size() < 2)
            return SecretStoreStatus::Failed;
        return dismissPrompt(scoped, reply.arguments().at(1).value<QDBusObjectPath>().path());
    }

    SecretStoreStatus deleteOwnSecrets(QMap<QString, QString> const& attributes) override
    {
        ensureSecretServiceDbusMetaTypes();
        ScopedPrivateSessionBus scoped;
        QStringList unlocked;
        QStringList locked;
        if (auto const status = findOwnItems(scoped, attributes, unlocked, locked); status != SecretStoreStatus::Ok)
            return status;
        if (unlocked.isEmpty() && locked.isEmpty()) {
            // As in readOwnSecret: a locked keyring may list nothing.
            QString path;
            return defaultKeyring(scoped, path);
        }
        SecretStoreStatus worst = locked.isEmpty() ? SecretStoreStatus::Ok : SecretStoreStatus::Locked;
        for (QString const& path : unlocked) {
            QDBusMessage reply;
            auto status = call(scoped, path, QStringLiteral("org.freedesktop.Secret.Item"), QStringLiteral("Delete"), {}, reply);
            if (status == SecretStoreStatus::Ok && !reply.arguments().isEmpty())
                status = dismissPrompt(scoped, reply.arguments().first().value<QDBusObjectPath>().path());
            if (status != SecretStoreStatus::Ok)
                worst = status;
        }
        return worst;
    }

    void cancel() override { m_cancelled.store(true); }

private:
    static inline QString const kServicePath = QStringLiteral("/org/freedesktop/secrets");

    static bool isOwnAttributes(QMap<QString, QString> const& attributes)
    {
        return attributes.value(QString::fromLatin1(kOwnAppAttribute)) == QLatin1String(kOwnAppName);
    }

    SecretStoreStatus call(
        ScopedPrivateSessionBus& scoped,
        QString const& path,
        QString const& interface,
        QString const& method,
        QVariantList const& arguments,
        QDBusMessage& replyOut)
    {
        if (m_cancelled.load())
            return SecretStoreStatus::Failed;
        if (!scoped.isConnected())
            return SecretStoreStatus::Unavailable;
        QDBusMessage message = QDBusMessage::createMethodCall(
            QStringLiteral("org.freedesktop.secrets"), path, interface, method);
        message.setArguments(arguments);
        // Never let the keyring ask for a password on Ravel's behalf.
        message.setInteractiveAuthorizationAllowed(false);
        replyOut = scoped.bus.call(message, QDBus::Block, m_timeoutMs);
        if (replyOut.type() != QDBusMessage::ErrorMessage)
            return SecretStoreStatus::Ok;
        QString const name = replyOut.errorName();
        if (name.endsWith(QStringLiteral(".IsLocked")))
            return SecretStoreStatus::Locked;
        switch (QDBusError(replyOut).type()) {
        case QDBusError::ServiceUnknown:
        case QDBusError::Disconnected:
        case QDBusError::NoServer:
            return SecretStoreStatus::Unavailable;
        case QDBusError::NoReply:
        case QDBusError::Timeout:
        case QDBusError::TimedOut:
            return SecretStoreStatus::NoReply;
        default:
            break;
        }
        // The service could not be started on demand.
        if (name.startsWith(QStringLiteral("org.freedesktop.DBus.Error.Spawn"))
            || name == QStringLiteral("org.freedesktop.DBus.Error.NameHasNoOwner"))
            return SecretStoreStatus::Unavailable;
        return SecretStoreStatus::Failed;
    }

    SecretStoreStatus defaultKeyring(ScopedPrivateSessionBus& scoped, QString& pathOut)
    {
        QDBusMessage reply;
        if (auto const status = call(scoped, kServicePath, QStringLiteral("org.freedesktop.Secret.Service"),
                QStringLiteral("ReadAlias"), { QStringLiteral("default") }, reply);
            status != SecretStoreStatus::Ok)
            return status;
        pathOut = reply.arguments().isEmpty() ? QString() : reply.arguments().first().value<QDBusObjectPath>().path();
        if (!isValidSecretServiceObjectPath(pathOut))
            return SecretStoreStatus::Unavailable; // "/" = no default keyring has been made yet
        if (auto const status = call(scoped, pathOut, QStringLiteral("org.freedesktop.DBus.Properties"),
                QStringLiteral("Get"),
                { QStringLiteral("org.freedesktop.Secret.Collection"), QStringLiteral("Locked") }, reply);
            status != SecretStoreStatus::Ok)
            return status;
        bool const isLocked = !reply.arguments().isEmpty()
            && reply.arguments().first().value<QDBusVariant>().variant().toBool();
        return isLocked ? SecretStoreStatus::Locked : SecretStoreStatus::Ok;
    }

    SecretStoreStatus findOwnItems(
        ScopedPrivateSessionBus& scoped,
        QMap<QString, QString> const& attributes,
        QStringList& unlockedOut,
        QStringList& lockedOut)
    {
        if (!isOwnAttributes(attributes))
            return SecretStoreStatus::Failed;
        QDBusMessage reply;
        if (auto const status = call(scoped, kServicePath, QStringLiteral("org.freedesktop.Secret.Service"),
                QStringLiteral("SearchItems"), { QVariant::fromValue(attributes) }, reply);
            status != SecretStoreStatus::Ok)
            return status;
        if (reply.arguments().size() < 2)
            return SecretStoreStatus::Failed;
        auto validPaths = [](QVariant const& arg) {
            QStringList paths = unpackObjectPathArray(arg);
            paths.removeIf([](QString const& path) { return !isValidSecretServiceObjectPath(path); });
            return paths;
        };
        unlockedOut = validPaths(reply.arguments().at(0));
        lockedOut = validPaths(reply.arguments().at(1));
        return SecretStoreStatus::Ok;
    }

    // A prompt means the keyring wants the person to unlock it first. Never show it.
    SecretStoreStatus dismissPrompt(ScopedPrivateSessionBus& scoped, QString const& promptPath)
    {
        if (promptPath.isEmpty() || promptPath == QStringLiteral("/"))
            return SecretStoreStatus::Ok;
        QDBusMessage reply;
        (void)call(scoped, promptPath, QStringLiteral("org.freedesktop.Secret.Prompt"), QStringLiteral("Dismiss"), {}, reply);
        return SecretStoreStatus::Locked;
    }

    std::atomic<bool> m_cancelled { false };
};

#else

class UnavailableSecretServiceClient final : public SecretServiceClient {
public:
    bool isServiceRegistered() override { return false; }
    bool searchAllItemMetadata(QVector<SecretServiceItemMeta>& out, QString& errorOut) override
    {
        out.clear();
        errorOut = QStringLiteral("Linux Secret Store support is not built into this binary.");
        return false;
    }
    bool fetchSingleItemSecret(QString const&, QByteArray& secretOut, bool& wasLockedOut, QString& errorOut) override
    {
        secureWipeByteArray(secretOut);
        wasLockedOut = false;
        errorOut = QStringLiteral("Linux Secret Store support is not built into this binary.");
        return false;
    }
};

#endif

}

std::shared_ptr<SecretServiceClient> SecretServiceClient::createDefault(int timeoutMs)
{
#ifdef RAVEL_HAS_QT_DBUS
    return std::make_shared<QtDbusSecretServiceClient>(timeoutMs);
#else
    Q_UNUSED(timeoutMs);
    return std::make_shared<UnavailableSecretServiceClient>();
#endif
}

}
