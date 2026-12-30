#include <QCryptographicHash>
#include "model/AgentSessionFile.h"

#include "credentials/CredentialTypes.h"

#include <QDataStream>
#include <QIODevice>
#include <QStringList>
#include <QUrl>

#include <algorithm>
#include <cerrno>
#include <memory>

#include <openssl/evp.h>
#include <sys/random.h>

namespace Ravel::AgentSessionFile {

namespace {

constexpr char kMagic[] = { 'R', 'A', 'V', 'A', 'G', 'E', 'N', 'T' };
constexpr qsizetype kMagicBytes = sizeof(kMagic);
constexpr char kFormatVersion = 2;
constexpr int kNonceBytes = 12;
constexpr int kTagBytes = 16;
constexpr qsizetype kHeaderBytes = kMagicBytes + 1 + kKeyIdBytes + kNonceBytes;
constexpr quint32 kContentsVersion = 1;

struct CipherContextDeleter {
    void operator()(EVP_CIPHER_CTX* context) const { EVP_CIPHER_CTX_free(context); }
};
using CipherContext = std::unique_ptr<EVP_CIPHER_CTX, CipherContextDeleter>;

unsigned char* bytes(QByteArray& data, qsizetype offset = 0)
{
    return reinterpret_cast<unsigned char*>(data.data()) + offset;
}

unsigned char const* bytes(QByteArray const& data, qsizetype offset = 0)
{
    return reinterpret_cast<unsigned char const*>(data.constData()) + offset;
}

}

qsizetype SiteStorage::byteSize() const
{
    qsizetype total = storageKey.size() * 2;
    for (auto const& [key, value] : items)
        total += (key.size() + value.size()) * 2;
    return total;
}

bool Contents::sameAs(Contents const& other) const
{
    return localStorage == other.localStorage
        && SessionCookiesStore::sameSnapshotContent(cookies, other.cookies);
}

void SiteStorage::wipe()
{
    if (items.isDetached()) {
        for (auto& item : items) {
            if (item.first.isDetached())
                secureWipeQString(item.first);
            if (item.second.isDetached())
                secureWipeQString(item.second);
        }
    }
    items.clear();
}

void Contents::wipe()
{
    if (cookies.isDetached()) {
        for (auto& cookie : cookies) {
            if (cookie.value.isDetached())
                secureWipeQString(cookie.value);
        }
    }
    cookies.clear();
    if (localStorage.isDetached()) {
        for (auto& site : localStorage)
            site.wipe();
    }
    localStorage.clear();
}

void Contents::addMissingSites(Contents const& older)
{
    // By whole site, parent and sub-domains included: half of one login and half of another is neither.
    auto const sameSite = [](QString a, QString b) {
        if (a.startsWith('.'))
            a.remove(0, 1);
        if (b.startsWith('.'))
            b.remove(0, 1);
        return a == b || a.endsWith(QLatin1Char('.') + b) || b.endsWith(QLatin1Char('.') + a);
    };
    auto const hostOf = [](SiteStorage const& site) { return QUrl(site.storageKey).host(); };
    QStringList known;
    for (auto const& cookie : std::as_const(cookies))
        known.append(cookie.domain);
    for (auto const& site : std::as_const(localStorage))
        known.append(hostOf(site));
    auto const isKnown = [&](QString const& host) {
        return std::any_of(known.cbegin(), known.cend(), [&](QString const& other) { return sameSite(host, other); });
    };
    for (auto const& cookie : older.cookies) {
        if (!isKnown(cookie.domain))
            cookies.append(cookie);
    }
    for (auto const& site : older.localStorage) {
        if (!isKnown(hostOf(site)))
            localStorage.append(site);
    }
}

QByteArray randomBytes(int count)
{
    QByteArray out(count, Qt::Uninitialized);
    qsizetype filled = 0;
    while (filled < out.size()) {
        ssize_t const got = ::getrandom(out.data() + filled, static_cast<size_t>(out.size() - filled), 0);
        if (got < 0) {
            if (errno == EINTR)
                continue;
            return {};
        }
        filled += got;
    }
    return out;
}

QByteArray encodeContents(Contents const& contents, qsizetype maxStorageBytes)
{
    QVector<SiteStorage const*> sites;
    qsizetype total = 0;
    for (SiteStorage const& site : contents.localStorage) {
        if (site.items.isEmpty())
            continue;
        sites.append(&site);
        total += site.byteSize();
    }
    while (total > maxStorageBytes && !sites.isEmpty()) {
        auto const biggest = std::max_element(sites.begin(), sites.end(),
            [](SiteStorage const* a, SiteStorage const* b) { return a->byteSize() < b->byteSize(); });
        total -= (*biggest)->byteSize();
        sites.erase(biggest);
    }

    QByteArray out;
    QDataStream stream(&out, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_0);
    QByteArray cookies = SessionCookiesStore::encodeSnapshot(contents.cookies);
    stream << kContentsVersion << cookies << static_cast<quint32>(sites.size());
    secureWipeByteArray(cookies);
    for (SiteStorage const* site : sites) {
        stream << site->storageKey << static_cast<quint32>(site->items.size());
        for (auto const& [key, value] : site->items)
            stream << key << value;
    }
    return out;
}

bool decodeContents(QByteArray const& data, Contents& out)
{
    out = {};
    QDataStream stream(data);
    stream.setVersion(QDataStream::Qt_6_0);
    quint32 version = 0;
    QByteArray cookies;
    quint32 siteCount = 0;
    stream >> version;
    if (version != kContentsVersion)
        return false;
    stream >> cookies >> siteCount;
    bool const cookiesOk = stream.status() == QDataStream::Ok
        && SessionCookiesStore::decodeSnapshot(cookies, out.cookies);
    secureWipeByteArray(cookies);
    if (!cookiesOk)
        return false;
    for (quint32 i = 0; i < siteCount && stream.status() == QDataStream::Ok; ++i) {
        SiteStorage site;
        quint32 itemCount = 0;
        stream >> site.storageKey >> itemCount;
        for (quint32 j = 0; j < itemCount && stream.status() == QDataStream::Ok; ++j) {
            QPair<QString, QString> item;
            stream >> item.first >> item.second;
            site.items.append(std::move(item));
        }
        out.localStorage.append(std::move(site));
    }
    if (stream.status() != QDataStream::Ok) {
        out = {};
        return false;
    }
    return true;
}

static QByteArray contextFor(QByteArray const& profile)
{
    return QByteArrayLiteral("Ravel/agent-logins/automation/") + QCryptographicHash::hash(profile, QCryptographicHash::Sha256);
}

QByteArray seal(QByteArray const& plaintext, QByteArray const& key, QByteArray const& keyId, QByteArray const& profile)
{
    if (key.size() != kKeyBytes || keyId.size() != kKeyIdBytes || plaintext.size() > kMaxFileBytes)
        return {};
    // A new random nonce for every save: one key never gets near the 2^32 saves that would matter.
    QByteArray const nonce = randomBytes(kNonceBytes);
    CipherContext const context(EVP_CIPHER_CTX_new());
    if (nonce.size() != kNonceBytes || !context)
        return {};

    QByteArray out;
    out.reserve(kHeaderBytes + plaintext.size() + kTagBytes);
    out.append(kMagic, kMagicBytes).append(kFormatVersion).append(keyId).append(nonce);
    out.resize(kHeaderBytes + plaintext.size() + kTagBytes);

    int written = 0;
    int finalWritten = 0;
    QByteArray const aad = contextFor(profile);
    bool const ok = EVP_EncryptInit_ex(context.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_SET_IVLEN, kNonceBytes, nullptr) == 1
        && EVP_EncryptInit_ex(context.get(), nullptr, nullptr, bytes(key), bytes(nonce)) == 1
        && (EVP_EncryptUpdate(context.get(), nullptr, &written, bytes(aad), static_cast<int>(aad.size())) == 1)
        && EVP_EncryptUpdate(context.get(), nullptr, &written, bytes(out), static_cast<int>(kHeaderBytes)) == 1
        && EVP_EncryptUpdate(context.get(), bytes(out, kHeaderBytes), &written, bytes(plaintext), static_cast<int>(plaintext.size())) == 1
        && EVP_EncryptFinal_ex(context.get(), bytes(out, kHeaderBytes + written), &finalWritten) == 1
        && written + finalWritten == plaintext.size()
        && EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_GET_TAG, kTagBytes, bytes(out, kHeaderBytes + plaintext.size())) == 1;
    return ok ? out : QByteArray();
}

std::optional<QByteArray> keyIdOf(QByteArray const& sealed)
{
    if (sealed.size() < kHeaderBytes + kTagBytes || !sealed.startsWith(QByteArrayView(kMagic, kMagicBytes))
        || (sealed.at(kMagicBytes) != kFormatVersion && sealed.at(kMagicBytes) != 1))
        return std::nullopt;
    return sealed.mid(kMagicBytes + 1, kKeyIdBytes);
}

std::optional<QByteArray> open(QByteArray const& sealed, QByteArray const& key, QByteArray const& profile)
{
    if (!keyIdOf(sealed).has_value() || sealed.size() > kMaxFileBytes + kHeaderBytes + kTagBytes || key.size() != kKeyBytes)
        return std::nullopt;
    CipherContext const context(EVP_CIPHER_CTX_new());
    if (!context)
        return std::nullopt;
    qsizetype const cipherBytes = sealed.size() - kHeaderBytes - kTagBytes;
    QByteArray plaintext(cipherBytes, Qt::Uninitialized);
    QByteArray tag = sealed.right(kTagBytes);
    int written = 0;
    int finalWritten = 0;
    QByteArray const aad = contextFor(profile);
    bool const ok = EVP_DecryptInit_ex(context.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_SET_IVLEN, kNonceBytes, nullptr) == 1
        && EVP_DecryptInit_ex(context.get(), nullptr, nullptr, bytes(key), bytes(sealed, kHeaderBytes - kNonceBytes)) == 1
        && (sealed.at(kMagicBytes) == 1 || EVP_DecryptUpdate(context.get(), nullptr, &written, bytes(aad), static_cast<int>(aad.size())) == 1)
        && EVP_DecryptUpdate(context.get(), nullptr, &written, bytes(sealed), static_cast<int>(kHeaderBytes)) == 1
        && EVP_DecryptUpdate(context.get(), bytes(plaintext), &written, bytes(sealed, kHeaderBytes), static_cast<int>(cipherBytes)) == 1
        && EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_SET_TAG, kTagBytes, bytes(tag)) == 1
        && EVP_DecryptFinal_ex(context.get(), bytes(plaintext, written), &finalWritten) == 1;
    if (!ok) {
        secureWipeByteArray(plaintext);
        return std::nullopt;
    }
    return plaintext;
}

}
