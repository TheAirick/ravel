#pragma once

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QVector>

#include <memory>

namespace Ravel {

// Non-secret metadata for a single org.freedesktop.Secret.Item.
struct SecretServiceItemMeta {
    QString objectPath;
    QString label;
    QMap<QString, QString> attributes;
    bool locked { false };
};

// How a call on one of Ravel's own keyring items went.
enum class SecretStoreStatus {
    Ok,
    NotFound,
    Unavailable, // no keyring service, or it has no default keyring
    Locked,
    NoReply, // the service is there but did not answer in time
    Failed,
};

// Abstract client for org.freedesktop.secrets (GNOME Keyring / KWallet).
// Indexing MUST use SearchItems + Properties.GetAll ONLY and NEVER invoke
// GetSecret or GetSecrets. On-demand fill fetches ONLY the single selected item.
class SecretServiceClient {
public:
    static constexpr int kMaxIndexedItems = 2000;
    static constexpr int kDbusTimeoutMs = 2500;

    virtual ~SecretServiceClient() = default;

    virtual bool isServiceRegistered() = 0;
    virtual bool searchAllItemMetadata(QVector<SecretServiceItemMeta>& out, QString& errorOut) = 0;
    virtual bool fetchSingleItemSecret(
        QString const& objectPath,
        QByteArray& secretOut,
        bool& wasLockedOut,
        QString& errorOut)
        = 0;

    // ---- Ravel's own items (RAV-130: the key of the agents' saved logins) ----
    // Items are found by their exact attributes, and only ever Ravel's own (see kOwnAppAttribute).
    // None of these ever asks the person to unlock anything: a locked keyring is reported as Locked.
    // `cancel()` may be called from another thread; the call under way still finishes (at most
    // kDbusTimeoutMs), later ones return Failed.
    static constexpr char const* kOwnAppAttribute = "application";
    static constexpr char const* kOwnAppName = "com.ravelbrowser.ravel";
    virtual SecretStoreStatus defaultKeyringStatus() { return SecretStoreStatus::Unavailable; }
    virtual SecretStoreStatus readOwnSecret(QMap<QString, QString> const& attributes, QByteArray& secretOut)
    {
        Q_UNUSED(attributes);
        Q_UNUSED(secretOut);
        return SecretStoreStatus::Unavailable;
    }
    virtual SecretStoreStatus storeOwnSecret(
        QString const& label,
        QMap<QString, QString> const& attributes,
        QByteArray const& secret)
    {
        Q_UNUSED(label);
        Q_UNUSED(attributes);
        Q_UNUSED(secret);
        return SecretStoreStatus::Unavailable;
    }
    virtual SecretStoreStatus deleteOwnSecrets(QMap<QString, QString> const& attributes)
    {
        Q_UNUSED(attributes);
        return SecretStoreStatus::Unavailable;
    }
    virtual void cancel() { }

    static bool isValidSecretServiceObjectPath(QString const& path);
    static std::shared_ptr<SecretServiceClient> createDefault(int timeoutMs = kDbusTimeoutMs);
};

}
