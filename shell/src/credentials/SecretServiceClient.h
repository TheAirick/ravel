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

    static bool isValidSecretServiceObjectPath(QString const& path);
    static std::shared_ptr<SecretServiceClient> createDefault();
};

}
