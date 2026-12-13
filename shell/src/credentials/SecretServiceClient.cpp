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

void ensureSecretServiceDbusMetaTypes()
{
    static std::once_flag s_flag;
    std::call_once(s_flag, []() {
        qDBusRegisterMetaType<QMap<QString, QString>>();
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
public:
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

        QDBusMessage const searchReply = scoped.bus.call(searchCall, QDBus::Block, kDbusTimeoutMs);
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

            QDBusMessage const propReply = scoped.bus.call(propCall, QDBus::Block, kDbusTimeoutMs);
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
            QDBusMessage const lockReply = scoped.bus.call(lockCall, QDBus::Block, kDbusTimeoutMs);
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

        QDBusMessage const openReply = scoped.bus.call(openCall, QDBus::Block, kDbusTimeoutMs);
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

        QDBusMessage const getReply = scoped.bus.call(getCall, QDBus::Block, kDbusTimeoutMs);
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

std::shared_ptr<SecretServiceClient> SecretServiceClient::createDefault()
{
#ifdef RAVEL_HAS_QT_DBUS
    return std::make_shared<QtDbusSecretServiceClient>();
#else
    return std::make_shared<UnavailableSecretServiceClient>();
#endif
}

}
