#pragma once

#include <QByteArray>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

#include <functional>

#if defined(__linux__) || defined(__GLIBC__)
#include <strings.h>
#endif

namespace Ravel {

// Overwrites sensitive QString storage using volatile writes before clearing so
// compilers cannot optimize away the wipe and secrets do not linger in heap memory.
inline void secureWipeQString(QString& value)
{
    if (!value.isEmpty()) {
        value.detach();
        volatile ushort* ptr = reinterpret_cast<volatile ushort*>(value.data());
        qsizetype const len = value.size();
        for (qsizetype i = 0; i < len; ++i)
            ptr[i] = 0;
    }
    value.clear();
    value.squeeze();
}

inline void secureWipeByteArray(QByteArray& value)
{
    if (!value.isEmpty()) {
        value.detach();
#if defined(__linux__) || defined(__GLIBC__)
        ::explicit_bzero(value.data(), static_cast<size_t>(value.size()));
#else
        volatile char* ptr = reinterpret_cast<volatile char*>(value.data());
        qsizetype const len = value.size();
        for (qsizetype i = 0; i < len; ++i)
            ptr[i] = 0;
#endif
    }
    value.clear();
    value.squeeze();
}

// What became of filling a login, and what tells it once the page has answered.
enum class CredentialFillOutcome {
    Succeeded,
    AbortedOriginMismatch,
    Failed,
};
using CredentialFillDone = std::function<void(CredentialFillOutcome outcome, QString const& detail)>;

// Non-secret credential metadata stored in the in-memory origin index (5-minute TTL).
// NEVER stores passwords, TOTP seeds, or tokens.
struct CredentialEntry {
    QString providerId;
    QString providerName;
    QString itemId;
    QString title;
    QString username;
    QStringList hosts;
    bool hasTotp { false };

    QVariantMap toVariantMap() const
    {
        return {
            { QStringLiteral("providerId"), providerId },
            { QStringLiteral("providerName"), providerName },
            { QStringLiteral("itemId"), itemId },
            { QStringLiteral("title"), title },
            { QStringLiteral("username"), username },
            { QStringLiteral("hosts"), hosts },
            { QStringLiteral("hasTotp"), hasTotp },
        };
    }
};

// Ephemeral on-demand secret fetched strictly after explicit user selection.
// Always wipes its buffers on destruction and move-from.
struct CredentialSecret {
    QString username;
    QString password;
    QString totp;

    CredentialSecret() = default;

    ~CredentialSecret()
    {
        wipe();
    }

    CredentialSecret(CredentialSecret const& other)
        : username(other.username)
        , password(other.password)
        , totp(other.totp)
    {
    }

    CredentialSecret& operator=(CredentialSecret const& other)
    {
        if (this != &other) {
            wipe();
            username = other.username;
            password = other.password;
            totp = other.totp;
        }
        return *this;
    }

    CredentialSecret(CredentialSecret&& other) noexcept
        : username(std::move(other.username))
        , password(std::move(other.password))
        , totp(std::move(other.totp))
    {
        other.wipe();
    }

    CredentialSecret& operator=(CredentialSecret&& other) noexcept
    {
        if (this != &other) {
            wipe();
            username = std::move(other.username);
            password = std::move(other.password);
            totp = std::move(other.totp);
            other.wipe();
        }
        return *this;
    }

    void wipe()
    {
        secureWipeQString(username);
        secureWipeQString(password);
        secureWipeQString(totp);
    }

    bool hasLoginSecret() const
    {
        return !username.isEmpty() || !password.isEmpty();
    }

    bool hasTotpSecret() const
    {
        return !totp.isEmpty();
    }
};

struct DetectedCredentialProvider {
    QString id;
    QString name;
    QString program;
    bool available { false };
    QString statusText;

    QVariantMap toVariantMap() const
    {
        return {
            { QStringLiteral("id"), id },
            { QStringLiteral("name"), name },
            { QStringLiteral("program"), program },
            { QStringLiteral("available"), available },
            { QStringLiteral("statusText"), statusText },
        };
    }
};

struct AutofillFieldContext {
    bool eligible { false };
    QString fieldKind;
    QRectF rect;
    bool hasUsernameField { false };
    bool hasPasswordField { false };
    bool hasOtpField { false };
    QString origin;
    int tabId { -1 };
    bool manualTrigger { false };
};

// Abstract backend interface used for clean unit tests and --verify-autofill isolation.
class CredentialBackendInterface {
public:
    virtual ~CredentialBackendInterface() = default;
    virtual QString providerId() const = 0;
    virtual QString providerName() const = 0;
    virtual bool listEntries(QVector<CredentialEntry>& out, QString& errorOut) = 0;
    virtual bool fetchSecret(QString const& itemId, bool totpOnly, CredentialSecret& out, QString& errorOut) = 0;
};

}
