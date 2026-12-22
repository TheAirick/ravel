// RAV-130: the encrypted file that holds the agents' logins, and the keyring calls that keep its key.
// The keyring is a fake one on a D-Bus of its own; the person's session bus is never used.

#include "credentials/CredentialBackends.h"
#include "credentials/SecretServiceClient.h"
#include "model/AgentSessionFile.h"
#include "model/AgentSessionStore.h"
#include "verify/FakeSecretService.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QTemporaryDir>

#include <iostream>

using namespace Ravel;
using Mode = FakeSecretService::Mode;

namespace {

int s_checks = 0;
int s_failures = 0;

void expect(bool ok, char const* what)
{
    ++s_checks;
    if (!ok) {
        ++s_failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

AgentSessionFile::Contents sampleContents()
{
    AgentSessionFile::Contents contents;
    SessionCookieRecord lasting;
    lasting.name = QStringLiteral("agent_login");
    lasting.value = QStringLiteral("COOKIE-SECRET-42");
    lasting.domain = QStringLiteral("login.example");
    lasting.expiryTimeMs = QDateTime::currentMSecsSinceEpoch() + 86400000;
    lasting.creationTimeMs = 1234567890123;
    lasting.persistent = true;
    lasting.secure = true;
    lasting.httpOnly = true;
    SessionCookieRecord sessionOnly = lasting;
    sessionOnly.name = QStringLiteral("agent_sess");
    sessionOnly.persistent = false;
    contents.cookies = { lasting, sessionOnly };
    // A lone surrogate is not valid Unicode, but pages may store one.
    QString const odd = QStringLiteral("a") + QChar(0xD800) + QStringLiteral("b");
    contents.localStorage = { { QStringLiteral("https://login.example"), { { QStringLiteral("token"), QStringLiteral("STORAGE-SECRET-42") }, { odd, odd } } } };
    return contents;
}

void testFile()
{
    using namespace AgentSessionFile;
    QByteArray const key = randomBytes(kKeyBytes);
    QByteArray const keyId = randomBytes(kKeyIdBytes);
    expect(key.size() == kKeyBytes && key != randomBytes(kKeyBytes), "keys are random");

    Contents const contents = sampleContents();
    QByteArray const plain = encodeContents(contents);
    expect(plain.contains("COOKIE-SECRET-42"), "the plain contents do hold the cookie");
    QByteArray const sealed = seal(plain, key, keyId);
    expect(!sealed.isEmpty() && keyIdOf(sealed) == keyId, "a sealed file names its key");
    QByteArray const wide(reinterpret_cast<char const*>(u"STORAGE"), 14);
    QByteArray const wideSwapped = [&]() { QByteArray b = wide; for (int i = 0; i + 1 < b.size(); i += 2) std::swap(b[i], b[i + 1]); return b; }();
    expect(plain.contains(wideSwapped), "the plain contents do hold the local storage");
    expect(!sealed.contains("COOKIE") && !sealed.contains("agent_login") && !sealed.contains("login.example")
            && !sealed.contains(wide) && !sealed.contains(wideSwapped) && !sealed.contains(key) && !sealed.contains(key.toBase64()),
        "a sealed file shows no cookie, site, local storage or key");
    expect(seal(plain, key, keyId) != sealed, "every save is encrypted differently");

    auto const opened = AgentSessionFile::open(sealed, key);
    Contents decoded;
    expect(opened.has_value() && decodeContents(*opened, decoded), "the right key opens it");
    expect(decoded.cookies == contents.cookies && decoded.localStorage == contents.localStorage, "everything comes back exactly, odd text and lasting cookies included");
    expect(!AgentSessionFile::open(sealed, randomBytes(kKeyBytes)).has_value(), "another key doesn't open it");

    bool anyOpened = false;
    for (qsizetype i = 0; i < sealed.size(); ++i) {
        QByteArray changed = sealed;
        changed[i] = static_cast<char>(changed[i] ^ 1);
        anyOpened = anyOpened || AgentSessionFile::open(changed, key).has_value();
    }
    expect(!anyOpened, "one changed bit anywhere is refused");
    for (qsizetype size : { qsizetype(0), qsizetype(7), qsizetype(36), qsizetype(52), sealed.size() - 1 })
        expect(!AgentSessionFile::open(sealed.left(size), key).has_value(), "a cut-off file is refused");
    expect(!keyIdOf("not such a file, but long enough to be one if you only look at the length").has_value(), "other files are refused");

    Contents cut;
    bool cutDecoded = false;
    for (qsizetype size = 0; size < plain.size(); size += 7)
        cutDecoded = cutDecoded || decodeContents(plain.left(size), cut);
    expect(!cutDecoded, "cut-off contents are refused");

    Contents big = contents;
    big.localStorage.append({ QStringLiteral("https://big.example"), { { QStringLiteral("k"), QString(5000, QLatin1Char('x')) } } });
    Contents kept;
    expect(decodeContents(encodeContents(big, 2000), kept) && kept.cookies == contents.cookies && kept.localStorage == contents.localStorage,
        "with too much local storage, the biggest site is left out and the rest stays");

    Contents readLater = contents;
    readLater.cookies[0].lastAccessTimeMs += 5000;
    expect(readLater.sameAs(contents), "only reading a cookie is no change");
    readLater.cookies[0].persistent = false;
    expect(!readLater.sameAs(contents), "a lasting cookie turned session-only is a change");

    auto cookieFor = [](QString const& domain, QString const& name) {
        SessionCookieRecord record;
        record.name = name;
        record.value = QStringLiteral("v");
        record.domain = domain;
        return record;
    };
    Contents newer;
    newer.cookies = { cookieFor(QStringLiteral("example.com"), QStringLiteral("new")) };
    newer.localStorage = { { QStringLiteral("https://shop.test"), {} } };
    Contents older;
    older.cookies = { cookieFor(QStringLiteral("www.example.com"), QStringLiteral("old")), cookieFor(QStringLiteral("shop.test"), QStringLiteral("old")),
        cookieFor(QStringLiteral("notexample.com"), QStringLiteral("old")) };
    older.localStorage = { { QStringLiteral("https://www.example.com"), {} }, { QStringLiteral("https://notexample.com"), {} } };
    newer.addMissingSites(older);
    expect(newer.cookies.size() == 2 && newer.cookies.at(1).domain == QStringLiteral("notexample.com") && newer.localStorage.size() == 2
            && newer.localStorage.at(1).storageKey == QStringLiteral("https://notexample.com"),
        "older logins only fill in sites the newer ones don't have, whole sites at a time");
}

void testKeyring(FakeSecretService& keyring)
{
    auto client = SecretServiceClient::createDefault();
    auto const attributes = AgentSessionStore::keyAttributes("0123456789abcdef");
    QByteArray secret;

    keyring.addItem({ QStringLiteral("Someone's password"), { { QStringLiteral("server"), QStringLiteral("login.example") }, { QStringLiteral("user"), QStringLiteral("person") } }, "hunter2" });
    expect(client->defaultKeyringStatus() == SecretStoreStatus::Ok, "an open keyring is found");
    expect(client->readOwnSecret(attributes, secret) == SecretStoreStatus::NotFound, "no key yet");
    expect(client->storeOwnSecret(QStringLiteral("Ravel test"), attributes, "a2V5") == SecretStoreStatus::Ok, "a key is stored");
    expect(client->readOwnSecret(attributes, secret) == SecretStoreStatus::Ok && secret == "a2V5", "and read back");
    expect(client->readOwnSecret(AgentSessionStore::keyAttributes("another-key-id--"), secret) == SecretStoreStatus::NotFound && secret.isEmpty(), "another key id is another key");
    expect(client->readOwnSecret({ { QStringLiteral("server"), QStringLiteral("login.example") } }, secret) == SecretStoreStatus::Failed && secret.isEmpty(),
        "these calls never read anyone else's item");
    expect(client->deleteOwnSecrets({}) == SecretStoreStatus::Failed && keyring.items().size() == 2, "nor delete one");

    QVector<SecretServiceItemMeta> listed;
    QString error;
    QVector<CredentialEntry> logins;
    expect(client->searchAllItemMetadata(listed, error) && listed.size() == 2, "the keyring lists both items");
    auto withHost = listed;
    for (auto& meta : withHost)
        meta.attributes.insert(QStringLiteral("url"), QStringLiteral("https://login.example"));
    CredentialBackends::entriesFromSecretServiceMetadata(withHost, logins);
    expect(logins.size() == 1 && logins.first().username == QStringLiteral("person"), "Ravel's own key is never offered as a login");

    keyring.setMode(Mode::Locked);
    expect(client->defaultKeyringStatus() == SecretStoreStatus::Locked, "a locked keyring is reported");
    expect(client->readOwnSecret(attributes, secret) == SecretStoreStatus::Locked && secret.isEmpty(), "a locked key is reported");
    expect(client->storeOwnSecret(QStringLiteral("x"), attributes, "eA==") == SecretStoreStatus::Locked, "nothing is stored in a locked keyring");
    keyring.setMode(Mode::LockedAndSilent);
    expect(client->readOwnSecret(attributes, secret) == SecretStoreStatus::Locked, "a locked keyring that lists nothing isn't taken for a missing key");
    expect(client->deleteOwnSecrets(attributes) == SecretStoreStatus::Locked, "nor for a deleted one");
    keyring.setMode(Mode::AsksBeforeWriting);
    keyring.takeCalls();
    expect(client->storeOwnSecret(QStringLiteral("x"), attributes, "eA==") == SecretStoreStatus::Locked, "a keyring that wants to ask counts as locked");
    QStringList const calls = keyring.takeCalls();
    expect(calls.contains(QStringLiteral("Dismiss")) && !calls.contains(QStringLiteral("Prompt")) && !calls.contains(QStringLiteral("Unlock")), "and its question is dismissed, never shown");
    keyring.setMode(Mode::Absent);
    expect(client->defaultKeyringStatus() == SecretStoreStatus::Unavailable, "no keyring is reported");
    expect(client->readOwnSecret(attributes, secret) == SecretStoreStatus::Unavailable, "no keyring, no key");
    keyring.setMode(Mode::Hangs);
    QElapsedTimer timer;
    timer.start();
    expect(client->readOwnSecret(attributes, secret) == SecretStoreStatus::NoReply && timer.elapsed() < 4000, "a keyring that never answers is given up on");
    keyring.setMode(Mode::Open);
    expect(client->deleteOwnSecrets(AgentSessionStore::keyAttributes()) == SecretStoreStatus::Ok && keyring.items().size() == 1
            && keyring.items().first().secret == "hunter2",
        "deleting removes Ravel's key and nothing else");
    client->cancel();
    expect(client->defaultKeyringStatus() == SecretStoreStatus::Failed, "after cancel nothing more is asked");
}

}

int main(int argc, char** argv)
{
    // Never the person's keyring, whatever happens below.
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/ravel-test-bus");
    QCoreApplication app(argc, argv);
    testFile();
    QString const own = QStringLiteral("own"), kept = QStringLiteral("stay signed in after Ravel closes");
    expect(AgentSessionStore::ownLoginsText(own, QStringLiteral("kept")).contains(kept), "says that logins are kept");
    expect(!AgentSessionStore::ownLoginsText(own, QStringLiteral("no-keyring")).contains(kept), "doesn't say so without a keyring");
    expect(AgentSessionStore::ownLoginsText(QStringLiteral("sandboxed"), QStringLiteral("private")).contains(QStringLiteral("wiped when Ravel closes")), "says that private ones are wiped");
    expect(AgentSessionStore::ownLoginsText(QStringLiteral("shared"), QStringLiteral("shared")).isEmpty(), "never says 'never yours' of the person's logins");

    QTemporaryDir dir;
    FakeSecretService keyring;
    QString error;
    bool const started = keyring.start(dir.path(), &error);
    expect(started, "the fake keyring starts");
    if (started) {
        qputenv("DBUS_SESSION_BUS_ADDRESS", keyring.address());
        testKeyring(keyring);
    } else {
        std::cerr << error.toStdString() << '\n';
    }
    std::cout << "ravel-agent-session-tests: " << (s_checks - s_failures) << "/" << s_checks << " checks passed\n";
    return s_failures == 0 ? 0 : 1;
}
