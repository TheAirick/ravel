#include "HostEnvironmentTest.h"
#include "config/HostEnvironment.h"
#include "config/RavelConfig.h"
#include "credentials/CredentialBackends.h"
#include "credentials/CredentialManager.h"
#include "credentials/CredentialMatcher.h"
#include "credentials/CredentialTypes.h"
#include "credentials/SecretServiceClient.h"
#include "model/UrlDisplayParts.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QMutex>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QTimer>
#include <QThread>

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

namespace {

int g_failures = 0;

void expect(bool cond, QString const& msg)
{
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << '\n';
        ++g_failures;
    }
}

bool waitUntil(std::function<bool()> const& pred, int timeoutMs = 3000)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        if (pred())
            return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
    return pred();
}

void writeExecutable(QString const& path, QByteArray const& body)
{
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(body);
        f.close();
        ::chmod(QFile::encodeName(path).constData(), 0755);
    }
}

class MockCredentialBackend final : public Ravel::CredentialBackendInterface {
public:
    QString id { QStringLiteral("1password") };
    QString name { QStringLiteral("1Password") };
    QVector<Ravel::CredentialEntry> entries;
    QMap<QString, QString> usernames;
    QMap<QString, QString> passwords;
    QMap<QString, QString> totps;
    std::atomic<int> listCalls { 0 };
    std::atomic<int> fetchCalls { 0 };
    std::atomic<bool> failList { false };
    std::atomic<bool> emptyWithError { false };
    QString listError { QStringLiteral("1Password is locked") };

    QString providerId() const override { return id; }
    QString providerName() const override { return name; }

    bool listEntries(QVector<Ravel::CredentialEntry>& out, QString& errorOut) override
    {
        ++listCalls;
        if (failList.load()) {
            errorOut = listError;
            out.clear();
            return false;
        }
        if (emptyWithError.load()) {
            errorOut = listError;
            out.clear();
            return true;
        }
        out = entries;
        return true;
    }

    bool fetchSecret(QString const& itemId, bool totpOnly, Ravel::CredentialSecret& out, QString& errorOut) override
    {
        ++fetchCalls;
        if (!passwords.contains(itemId) && !totps.contains(itemId)) {
            errorOut = QStringLiteral("Not found");
            return false;
        }
        if (totpOnly) {
            out.totp = totps.value(itemId);
            return !out.totp.isEmpty();
        }
        out.username = usernames.value(itemId);
        out.password = passwords.value(itemId);
        out.totp = totps.value(itemId);
        return out.hasLoginSecret();
    }
};

class MockSecretServiceClient final : public Ravel::SecretServiceClient {
public:
    bool registered { true };
    QVector<Ravel::SecretServiceItemMeta> items;
    QMap<QString, QByteArray> secrets;
    QSet<QString> lockedPaths;
    std::atomic<int> searchCalls { 0 };
    std::atomic<int> getSecretCalls { 0 };
    QString lastFetchedPath;

    std::atomic<bool> throwOnDetection { false };
    std::atomic<bool> throwOnSearch { false };
    bool pauseSearch { false };
    QSemaphore resumeSearch;

    bool isServiceRegistered() override
    {
        if (throwOnDetection.load())
            throw std::runtime_error("private detection detail");
        return registered;
    }

    bool searchAllItemMetadata(QVector<Ravel::SecretServiceItemMeta>& out, QString& errorOut) override
    {
        Q_UNUSED(errorOut);
        ++searchCalls;
        if (pauseSearch && !resumeSearch.tryAcquire(1, 10000))
            throw std::runtime_error("test search was never released");
        if (throwOnSearch.load())
            throw std::runtime_error("private search detail");
        out = items;
        return true;
    }

    bool fetchSingleItemSecret(
        QString const& objectPath,
        QByteArray& secretOut,
        bool& wasLockedOut,
        QString& errorOut) override
    {
        ++getSecretCalls;
        lastFetchedPath = objectPath;
        wasLockedOut = false;
        if (lockedPaths.contains(objectPath)) {
            wasLockedOut = true;
            errorOut = QStringLiteral("Your Linux Secret Store is locked \u2014 unlock GNOME Keyring or KWallet and try again.");
            return false;
        }
        if (!secrets.contains(objectPath)) {
            errorOut = QStringLiteral("Secret not found.");
            return false;
        }
        secretOut = secrets.value(objectPath);
        return true;
    }
};

void testOriginAndTransportBoundaries()
{
    using Ravel::CredentialMatcher;

    auto const gh = CredentialMatcher::parseEligibleOrigin(QStringLiteral("https://github.com/login"));
    expect(gh.eligible && gh.scheme == QStringLiteral("https") && gh.host == QStringLiteral("github.com")
            && gh.origin == QStringLiteral("https://github.com"),
        QStringLiteral("https://github.com/login is eligible"));

    auto const ghPort = CredentialMatcher::parseEligibleOrigin(QStringLiteral("https://app.github.com:8443/auth"));
    expect(ghPort.eligible && ghPort.origin == QStringLiteral("https://app.github.com:8443"),
        QStringLiteral("https with custom port preserves port in canonical origin"));

    auto const ghDefaultPort = CredentialMatcher::parseEligibleOrigin(QStringLiteral("https://github.com:443/login"));
    expect(ghDefaultPort.eligible && ghDefaultPort.origin == QStringLiteral("https://github.com"),
        QStringLiteral("https default port 443 normalizes cleanly"));

    auto const localHost = CredentialMatcher::parseEligibleOrigin(QStringLiteral("http://localhost:3000/login"));
    expect(localHost.eligible && localHost.origin == QStringLiteral("http://localhost:3000"),
        QStringLiteral("http://localhost:3000 is eligible for local dev"));

    auto const localIp = CredentialMatcher::parseEligibleOrigin(QStringLiteral("http://127.0.0.1:8080/signin"));
    expect(localIp.eligible && localIp.origin == QStringLiteral("http://127.0.0.1:8080"),
        QStringLiteral("http://127.0.0.1 is eligible for local dev"));

    for (QString const& refused : {
             QStringLiteral("http://github.com/login"),
             QStringLiteral("http://example.com/"),
             QStringLiteral("http://192.168.1.1/login"),
             QStringLiteral("http://10.0.0.1/admin"),
             QStringLiteral("file:///tmp/login.html"),
             QStringLiteral("data:text/html,<input type=password>"),
             QStringLiteral("javascript:alert(1)"),
             QStringLiteral("about:blank"),
             QStringLiteral("ravel://settings"),
             QStringLiteral("ravel://settings#passwords"),
             QStringLiteral("ravel://settings/passwords#credentials-provider"),
             QStringLiteral("ftp://example.com/"),
             QStringLiteral("https://evil.com@github.com/login"),
             QStringLiteral(""),
         }) {
        expect(!CredentialMatcher::isOriginEligible(refused),
            QStringLiteral("origin strictly refused: ") + refused);
    }

    expect(CredentialMatcher::originsMatchExactly(
               QStringLiteral("https://github.com/login"),
               QStringLiteral("https://github.com/sessions/two-factor")),
        QStringLiteral("same origin different paths match"));
    expect(!CredentialMatcher::originsMatchExactly(
               QStringLiteral("https://github.com/login"),
               QStringLiteral("https://app.github.com/login")),
        QStringLiteral("subdomain change fails exact origin check"));
    expect(!CredentialMatcher::originsMatchExactly(
               QStringLiteral("http://127.0.0.1:8001/login"),
               QStringLiteral("http://127.0.0.1:8002/login")),
        QStringLiteral("port change fails exact origin check"));
    expect(CredentialMatcher::originsMatchExactly(
               QStringLiteral("http://example.com/a"),
               QStringLiteral("http://example.com/b")) == false,
        QStringLiteral("ineligible http internet origins never match"));

    // RAV-497 (DIFF-07): WHATWG backslash authority & octal/hex IPv4 canonicalization.
    auto const backslashOrigin = CredentialMatcher::parseEligibleOrigin(QStringLiteral("https://evil.com\\@github.com/login"));
    expect(backslashOrigin.eligible && backslashOrigin.host == QStringLiteral("evil.com"),
        QStringLiteral("DIFF-07: backslash authority resolves to evil.com, never github.com"));
    auto const octalLoopback = CredentialMatcher::parseEligibleOrigin(QStringLiteral("http://0177.0.0.1:8080/login"));
    expect(octalLoopback.eligible && octalLoopback.host == QStringLiteral("127.0.0.1")
            && octalLoopback.origin == QStringLiteral("http://127.0.0.1:8080"),
        QStringLiteral("DIFF-07: octal IPv4 loopback canonicalizes via WHATWG parser to 127.0.0.1"));
    auto const hexLoopback = CredentialMatcher::parseEligibleOrigin(QStringLiteral("http://0x7f000001:3000/login"));
    expect(hexLoopback.eligible && hexLoopback.host == QStringLiteral("127.0.0.1"),
        QStringLiteral("DIFF-07: hex IPv4 loopback canonicalizes via WHATWG parser to 127.0.0.1"));

    // RAV-497 (UI-03 / UI-06): Unified origin representation across CredentialMatcher and
    // UrlDisplayParts::canonical_origin_key(): reject port 0, keep IPv6 brackets, and agree
    // across default ports, custom ports, numeric IPv4, IPv6, uppercase, trailing dots, and IDNs.
    for (QString const& zeroPortUrl : {
             QStringLiteral("https://example.com:0/login"),
             QStringLiteral("http://127.0.0.1:0/login"),
             QStringLiteral("http://[::1]:0/login"),
         }) {
        auto const parsedZero = CredentialMatcher::parseEligibleOrigin(zeroPortUrl);
        expect(!parsedZero.eligible && parsedZero.origin.isEmpty()
                && Ravel::canonical_origin_key(zeroPortUrl).isEmpty(),
            QStringLiteral("UI-03: explicit port 0 rejected consistently across CredentialMatcher and canonical_origin_key: ") + zeroPortUrl);
    }
    for (auto const& [rawUrl, expectedOrigin] : QVector<QPair<QString, QString>> {
             { QStringLiteral("https://example.com:443/login"), QStringLiteral("https://example.com") },
             { QStringLiteral("https://EXAMPLE.COM/login"), QStringLiteral("https://example.com") },
             { QStringLiteral("https://example.com./login"), QStringLiteral("https://example.com") },
             { QStringLiteral("https://example.com:8443/login"), QStringLiteral("https://example.com:8443") },
             { QStringLiteral("http://0177.0.0.1:8080/login"), QStringLiteral("http://127.0.0.1:8080") },
             { QStringLiteral("http://0x7f000001:3000/login"), QStringLiteral("http://127.0.0.1:3000") },
             { QStringLiteral("http://127.1:8080/login"), QStringLiteral("http://127.0.0.1:8080") },
             { QStringLiteral("http://[::1]:8080/login"), QStringLiteral("http://[::1]:8080") },
             { QStringLiteral("https://[::1]/login"), QStringLiteral("https://[::1]") },
             { QStringLiteral("https://[2001:db8::1]:443/login"), QStringLiteral("https://[2001:db8::1]") },
             { QStringLiteral("https://b\u00FCcher.example/login"), QStringLiteral("https://xn--bcher-kva.example") },
         }) {
        auto const cm = CredentialMatcher::parseEligibleOrigin(rawUrl);
        QString const ck = Ravel::canonical_origin_key(rawUrl);
        expect(cm.eligible && cm.origin == expectedOrigin && ck == expectedOrigin,
            QStringLiteral("UI-03: origin parity for '%1' (CredentialMatcher='%2', canonical_origin_key='%3', expected='%4')")
                .arg(rawUrl, cm.origin, ck, expectedOrigin));
    }
}

void testFailClosedHostMatching()
{
    using Ravel::CredentialMatcher;

    // Positive matches: (a) exact, (b) subdomain of stored entry, (c) www. -> apex ONLY
    expect(CredentialMatcher::hostsMatch(QStringLiteral("github.com"), QStringLiteral("github.com")),
        QStringLiteral("M2 exact domain match"));
    expect(CredentialMatcher::hostsMatch(QStringLiteral("login.github.com"), QStringLiteral("github.com")),
        QStringLiteral("M2 page subdomain matches stored apex github.com"));
    expect(CredentialMatcher::hostsMatch(QStringLiteral("login.bank.co.at"), QStringLiteral("bank.co.at")),
        QStringLiteral("M2 page subdomain matches stored bank.co.at"));
    expect(CredentialMatcher::hostsMatch(QStringLiteral("bank.co.at"), QStringLiteral("www.bank.co.at")),
        QStringLiteral("M2 stored www.bank.co.at matches apex bank.co.at"));
    expect(CredentialMatcher::hostsMatch(QStringLiteral("github.com"), QStringLiteral("www.github.com")),
        QStringLiteral("M2 stored www.github.com matches apex github.com"));
    expect(CredentialMatcher::hostsMatch(QStringLiteral("127.0.0.1"), QStringLiteral("127.0.0.1")),
        QStringLiteral("M2 exact IP match"));
    expect(CredentialMatcher::hostsMatch(QStringLiteral("localhost"), QStringLiteral("localhost")),
        QStringLiteral("M2 exact localhost match"));

    // Fail-closed Opus probe pairs: ALL MUST RETURN FALSE (no eTLD+1 sibling widening!)
    for (auto const& pair : QVector<QPair<QString, QString>> {
             { QStringLiteral("evil.co.at"), QStringLiteral("bank.co.at") },
             { QStringLiteral("evil.com.es"), QStringLiteral("bank.com.es") },
             { QStringLiteral("evil.co.uk"), QStringLiteral("bank.co.uk") },
             { QStringLiteral("evil.com.au"), QStringLiteral("bank.com.au") },
             { QStringLiteral("evil.vercel.app"), QStringLiteral("victim.vercel.app") },
             { QStringLiteral("evil.github.io"), QStringLiteral("victim.github.io") },
             { QStringLiteral("attacker.blogspot.com"), QStringLiteral("victim.blogspot.com") },
             { QStringLiteral("evil.ngrok.io"), QStringLiteral("victim.ngrok.io") },
             { QStringLiteral("evil.azurestaticapps.net"), QStringLiteral("victim.azurestaticapps.net") },
             { QStringLiteral("evil.co.ke"), QStringLiteral("bank.co.ke") },
             { QStringLiteral("evil.com.pk"), QStringLiteral("bank.com.pk") },
             { QStringLiteral("evil.github.io"), QStringLiteral("victim.github.io") },
             { QStringLiteral("evil.co.zz"), QStringLiteral("bank.co.zz") },
             { QStringLiteral("evil.co.at"), QStringLiteral("www.bank.co.at") },
             { QStringLiteral("evil-github.com"), QStringLiteral("github.com") },
             { QStringLiteral("github.com.evil.org"), QStringLiteral("github.com") },
             { QStringLiteral("github.com"), QStringLiteral("login.github.com") },
             { QStringLiteral("app.github.com"), QStringLiteral("login.github.com") },
             { QStringLiteral("example.co.uk"), QStringLiteral("co.uk") },
             { QStringLiteral("bank.co.at"), QStringLiteral("co.at") },
             { QStringLiteral("github.com"), QStringLiteral("com") },
             { QStringLiteral("alice.github.io"), QStringLiteral("github.io") },
             { QStringLiteral("victim.blogspot.com"), QStringLiteral("blogspot.com") },
             // RAV-497 (L4-86): Public Suffix List multi-tenant platforms via pinned Ladybird PSL.
             { QStringLiteral("evil.vercel.app"), QStringLiteral("vercel.app") },
             { QStringLiteral("evil.pages.dev"), QStringLiteral("pages.dev") },
             { QStringLiteral("evil.netlify.app"), QStringLiteral("netlify.app") },
             { QStringLiteral("evil.fly.dev"), QStringLiteral("fly.dev") },
             { QStringLiteral("127.0.0.1"), QStringLiteral("example.com") },
             { QStringLiteral("127.0.0.1"), QStringLiteral("127.0.0.2") },
             { QStringLiteral("localhost.evil.com"), QStringLiteral("localhost") },
             { QStringLiteral("github.com"), QStringLiteral("*.github.com") },
         }) {
        expect(!CredentialMatcher::hostsMatch(pair.first, pair.second),
            QStringLiteral("M2 fail-closed rejects page='%1' vs entry='%2'").arg(pair.first, pair.second));
    }

    // Exact host ranked before apex->subdomain match
    Ravel::CredentialEntry apexEntry;
    apexEntry.itemId = QStringLiteral("apex");
    apexEntry.title = QStringLiteral("AAA Apex");
    apexEntry.hosts = { QStringLiteral("github.com") };
    Ravel::CredentialEntry exactEntry;
    exactEntry.itemId = QStringLiteral("exact");
    exactEntry.title = QStringLiteral("ZZZ Exact");
    exactEntry.hosts = { QStringLiteral("login.github.com") };
    auto const loginOrigin = CredentialMatcher::parseEligibleOrigin(QStringLiteral("https://login.github.com/auth"));
    auto const filtered = CredentialMatcher::filterEntriesForOrigin({ apexEntry, exactEntry }, loginOrigin);
    expect(filtered.size() == 2 && filtered.at(0).itemId == QStringLiteral("exact"),
        QStringLiteral("exact host match is ranked before apex parent match"));

    // Item ID sanitization (leading dash & control chars rejected)
    expect(CredentialMatcher::isValidItemId(QStringLiteral("abc123_def/login")), QStringLiteral("normal itemId accepted"));
    expect(CredentialMatcher::isValidItemId(QStringLiteral("/org/freedesktop/secrets/collection/login/1")),
        QStringLiteral("Secret Service object path itemId accepted"));
    expect(!CredentialMatcher::isValidItemId(QStringLiteral("")), QStringLiteral("empty itemId rejected"));
    expect(!CredentialMatcher::isValidItemId(QStringLiteral("-v")), QStringLiteral("leading dash -v rejected"));
    expect(!CredentialMatcher::isValidItemId(QStringLiteral("--all")), QStringLiteral("leading --all rejected"));
    expect(!CredentialMatcher::isValidItemId(QStringLiteral("bad\nid")), QStringLiteral("newline in itemId rejected"));
}

void testMemoryWipe()
{
    Ravel::CredentialSecret secret;
    secret.username = QStringLiteral("alice@example.com");
    secret.password = QStringLiteral("SuperSecret!123");
    secret.totp = QStringLiteral("123456");
    secret.wipe();
    expect(secret.username.isEmpty() && secret.password.isEmpty() && secret.totp.isEmpty(),
        QStringLiteral("CredentialSecret::wipe clears all sensitive fields"));

    QByteArray raw = QByteArrayLiteral("sensitive-buffer");
    Ravel::secureWipeByteArray(raw);
    expect(raw.isEmpty(), QStringLiteral("secureWipeByteArray clears buffer"));
}

void testTotpSanitizationAndBackendParsers()
{
    using Ravel::CredentialBackends;

    // M3: Strict TOTP digit sanitization — NEVER pass through Base32 seeds or URIs!
    expect(CredentialBackends::extractCleanTotpDigits(QStringLiteral("JBSWY3DPEHPK3PXP")).isEmpty(),
        QStringLiteral("M3: Base32 seed JBSWY3DPEHPK3PXP returns empty string"));
    expect(CredentialBackends::extractCleanTotpDigits(QStringLiteral("otpauth://totp/GitHub:alice?secret=JBSWY3DPEHPK3PXP")).isEmpty(),
        QStringLiteral("M3: otpauth URI returns empty string"));
    expect(CredentialBackends::extractCleanTotpDigits(QStringLiteral("123")).isEmpty(),
        QStringLiteral("M3: 3-digit string rejected"));
    expect(CredentialBackends::extractCleanTotpDigits(QStringLiteral("12345678901")).isEmpty(),
        QStringLiteral("M3: 11-digit string rejected"));
    expect(CredentialBackends::extractCleanTotpDigits(QStringLiteral("654 321")) == QStringLiteral("654321"),
        QStringLiteral("M3: spaced 6-digit TOTP normalized cleanly"));
    expect(CredentialBackends::extractCleanTotpDigits(QStringLiteral("1234-5678")) == QStringLiteral("12345678"),
        QStringLiteral("M3: hyphenated 8-digit TOTP normalized cleanly"));

    // 1. 1Password list & item JSON (includeTotp=false omits TOTP; includeTotp=true extracts numeric only)
    {
        expect(Ravel::CredentialMatcher::isValidItemId(QStringLiteral("5yjea5vqq5h6tp0rgkm3wzr74a")),
            QStringLiteral("real 26-char alphanumeric 1Password item ID passes isValidItemId"));

        QByteArray const listJson = R"([
            {
                "id": "5yjea5vqq5h6tp0rgkm3wzr74a",
                "title": "GitHub",
                "additional_information": "alice@example.com",
                "urls": [{"primary": true, "href": "https://github.com/login"}],
                "tags": ["2fa"]
            },
            {
                "id": "op-url-fallback-2",
                "title": "Obsidian",
                "additional_information": "reader@example.com",
                "urls": [{"primary": true, "url": "https://obsidian.md/account"}]
            },
            {
                "id": "-bad-flag-id",
                "title": "Malicious",
                "urls": [{"href": "https://github.com"}]
            }
        ])";
        QVector<Ravel::CredentialEntry> entries;
        expect(CredentialBackends::parseOnePasswordListJson(listJson, entries),
            QStringLiteral("parseOnePasswordListJson succeeds"));
        expect(entries.size() == 2
                && entries.at(0).itemId == QStringLiteral("5yjea5vqq5h6tp0rgkm3wzr74a")
                && entries.at(0).username == QStringLiteral("alice@example.com")
                && entries.at(0).hosts == QStringList({ QStringLiteral("github.com") })
                && entries.at(0).hasTotp
                && entries.at(1).itemId == QStringLiteral("op-url-fallback-2")
                && entries.at(1).hosts == QStringList({ QStringLiteral("obsidian.md") }),
            QStringLiteral("1Password parser accepts 26-char IDs, urls[].href and urls[].url fallback, and skips leading-dash IDs"));

        QByteArray const itemJson = R"({
            "id": "op-item-1",
            "fields": [
                {"id": "username", "purpose": "USERNAME", "value": "alice@example.com"},
                {"id": "password", "purpose": "PASSWORD", "value": "P@ss\"'\\$;123"},
                {"id": "otp", "type": "OTP", "totp": "654 321"}
            ]
        })";
        Ravel::CredentialSecret loginOnlySecret;
        expect(CredentialBackends::parseOnePasswordItemJson(itemJson, loginOnlySecret, false),
            QStringLiteral("parseOnePasswordItemJson(includeTotp=false) succeeds"));
        expect(loginOnlySecret.username == QStringLiteral("alice@example.com")
                && loginOnlySecret.password == QStringLiteral("P@ss\"'\\$;123")
                && loginOnlySecret.totp.isEmpty(),
            QStringLiteral("M3: normal 1Password login parse does not populate totp"));

        Ravel::CredentialSecret withTotpSecret;
        expect(CredentialBackends::parseOnePasswordItemJson(itemJson, withTotpSecret, true)
                && withTotpSecret.totp == QStringLiteral("654321"),
            QStringLiteral("1Password item parser extracts clean numeric TOTP when requested"));
    }

    // 2. Bitwarden (rbw): parseBitwardenGetOutput MUST NEVER populate totp from Base32 seed!
    {
        QByteArray const rbwJson = R"([
            {"id":"bw-42","name":"GitLab","user":"dev@example.org","uris":["https://gitlab.com/users/sign_in"],"totp":true}
        ])";
        QVector<Ravel::CredentialEntry> entries;
        expect(CredentialBackends::parseBitwardenListOutput(rbwJson, entries)
                && entries.size() == 1
                && entries.at(0).itemId == QStringLiteral("bw-42")
                && entries.at(0).hosts == QStringList({ QStringLiteral("gitlab.com") })
                && entries.at(0).hasTotp,
            QStringLiteral("Bitwarden rbw JSON list parser extracts host & totp flag"));

        QByteArray const rbwTsv = "bw-7\tcodeberg.org\talice\n";
        expect(CredentialBackends::parseBitwardenListOutput(rbwTsv, entries)
                && entries.size() == 1 && entries.at(0).hosts == QStringList({ QStringLiteral("codeberg.org") }),
            QStringLiteral("Bitwarden rbw TSV fallback parser works"));

        QByteArray const rbwGetSeed = R"({"data":{"username":"dev@example.org","password":"bw-secret-value","totp":"JBSWY3DPEHPK3PXP"}})";
        Ravel::CredentialSecret secret;
        expect(CredentialBackends::parseBitwardenGetOutput(rbwGetSeed, secret)
                && secret.username == QStringLiteral("dev@example.org")
                && secret.password == QStringLiteral("bw-secret-value")
                && secret.totp.isEmpty(),
            QStringLiteral("M3: Bitwarden rbw get JSON with Base32 seed leaves secret.totp strictly empty"));
    }

    // 3. Linux Secret Service metadata-only conversion & path validation (M4)
    {
        expect(Ravel::SecretServiceClient::isValidSecretServiceObjectPath(
                   QStringLiteral("/org/freedesktop/secrets/collection/login/1")),
            QStringLiteral("M4 valid Secret Service object path accepted"));
        expect(!Ravel::SecretServiceClient::isValidSecretServiceObjectPath(QStringLiteral("/etc/passwd")),
            QStringLiteral("M4 non-secrets path rejected"));
        expect(!Ravel::SecretServiceClient::isValidSecretServiceObjectPath(
                   QStringLiteral("/org/freedesktop/secrets/collection/login/1\n")),
            QStringLiteral("M4 control char in object path rejected"));

        Ravel::SecretServiceItemMeta meta;
        meta.objectPath = QStringLiteral("/org/freedesktop/secrets/collection/login/42");
        meta.label = QStringLiteral("GitHub Login");
        meta.attributes.insert(QStringLiteral("origin_url"), QStringLiteral("https://github.com/login"));
        meta.attributes.insert(QStringLiteral("username_value"), QStringLiteral("erik"));

        QVector<Ravel::CredentialEntry> ssEntries;
        expect(CredentialBackends::entriesFromSecretServiceMetadata({ meta }, ssEntries)
                && ssEntries.size() == 1
                && ssEntries.at(0).itemId == meta.objectPath
                && ssEntries.at(0).username == QStringLiteral("erik")
                && ssEntries.at(0).hosts == QStringList({ QStringLiteral("github.com") }),
            QStringLiteral("M4 Secret Service metadata builder produces clean non-secret CredentialEntry"));
    }

    // 4. KeePassXC & pass parsers
    {
        QByteArray const kpLs = "Work/\nWork/github.com/alice\n";
        QVector<Ravel::CredentialEntry> kpEntries;
        expect(CredentialBackends::parseKeepassxcListOutput(kpLs, kpEntries)
                && kpEntries.size() == 1
                && kpEntries.at(0).hosts == QStringList({ QStringLiteral("github.com") }),
            QStringLiteral("KeePassXC list parser extracts host from path"));

        QByteArray const kpShow = "Title: alice\nUserName: alice@work.org\nPassword:  leading-space-pw\nTOTP: 112233\n";
        Ravel::CredentialSecret kpSecret;
        expect(CredentialBackends::parseKeepassxcShowOutput(kpShow, kpSecret, false)
                && kpSecret.username == QStringLiteral("alice@work.org")
                && kpSecret.password == QStringLiteral(" leading-space-pw")
                && kpSecret.totp.isEmpty(),
            QStringLiteral("M3: KeePassXC normal login parse omits TOTP"));

        QTemporaryDir passDir;
        QDir().mkpath(passDir.filePath(QStringLiteral("github.com")));
        QFile gpgFile(passDir.filePath(QStringLiteral("github.com/alice.gpg")));
        expect(gpgFile.open(QIODevice::WriteOnly), QStringLiteral("create dummy .gpg file in temp store"));
        gpgFile.close();
        QVector<Ravel::CredentialEntry> passEntries;
        expect(CredentialBackends::listPassStoreDirectory(passDir.path(), passEntries)
                && passEntries.size() == 1
                && passEntries.at(0).itemId == QStringLiteral("github.com/alice")
                && passEntries.at(0).username == QStringLiteral("alice")
                && passEntries.at(0).hosts == QStringList({ QStringLiteral("github.com") }),
            QStringLiteral("pass store scanner discovers entries without decryption"));

        QByteArray const passShow = "my-pass-secret\nusername: alice@example.com\n";
        Ravel::CredentialSecret passSecret;
        expect(CredentialBackends::parsePassShowOutput(passShow, passSecret)
                && passSecret.password == QStringLiteral("my-pass-secret")
                && passSecret.username == QStringLiteral("alice@example.com"),
            QStringLiteral("pass show parser extracts password and username"));
    }
}

void testSubprocessSecurityHardening()
{
    using Ravel::CredentialBackends;

    QTemporaryDir tmp;
    QString const marker = tmp.filePath(QStringLiteral("shell-pwned"));
    QString const echoScript = tmp.filePath(QStringLiteral("echo-args"));
    writeExecutable(echoScript, "#!/bin/sh\nprintf '%s\\n' \"$@\"\n");

    QByteArray out;
    QString err;
    QString const hostileArg = QStringLiteral("$(touch %1)").arg(marker);
    expect(CredentialBackends::runSubprocess(echoScript, { QStringLiteral("--"), hostileArg }, out, err),
        QStringLiteral("argv subprocess executes cleanly"));
    expect(!QFileInfo::exists(marker) && QString::fromUtf8(out).contains(hostileArg),
        QStringLiteral("zero shell injection when passing metacharacters in argv"));

    QString const sleepScript = tmp.filePath(QStringLiteral("slow-cmd"));
    writeExecutable(sleepScript, "#!/bin/sh\nsleep 5\n");
    expect(!CredentialBackends::runSubprocess(sleepScript, {}, out, err, 200),
        QStringLiteral("slow subprocess is killed cleanly on timeout"));
    expect(out.isEmpty() && err.contains(QStringLiteral("timed out")),
        QStringLiteral("timed out subprocess wipes stdout and reports timeout"));

    QString const bigScript = tmp.filePath(QStringLiteral("big-cmd"));
    writeExecutable(bigScript, "#!/bin/sh\nhead -c 65536 /dev/zero | tr '\\0' 'A'\n");
    expect(!CredentialBackends::runSubprocess(bigScript, {}, out, err, 2000, 1024),
        QStringLiteral("oversized subprocess output is rejected cleanly"));
    expect(out.isEmpty(), QStringLiteral("oversized subprocess wipes partial stdout"));
}

// RAV-58: pass, gpg, bw, op and keepassxc-cli run on the host's C library: they must not inherit the
// Mesa variables ravel-portable sets for Ravel itself (gpg-agent would pass them to every pinentry).
void testSubprocessGetsHostEnvironment()
{
    using Ravel::CredentialBackends;
    namespace HostEnvironment = Ravel::HostEnvironment;

    QTemporaryDir tmp;
    QString const envScript = tmp.filePath(QStringLiteral("env-dump"));
    writeExecutable(envScript, "#!/bin/sh\nenv -0\n");
    using HostEnvironmentTest::kRavelOnlyGlVariables;
    bool const hadXdg = qEnvironmentVariableIsSet("XDG_DATA_DIRS");
    QByteArray const oldXdg = qgetenv("XDG_DATA_DIRS");
    qputenv("XDG_DATA_DIRS", "/usr/share/user-own");
    for (QString const& name : kRavelOnlyGlVariables) {
        QByteArray const key = name.toLatin1();
        qunsetenv(key.constData());
        HostEnvironment::setForRavelOnly(key.constData(), QByteArray("/nix/store/fake-mesa/") + key);
    }
    HostEnvironment::setForRavelOnly("XDG_DATA_DIRS", "/usr/share/user-own:/nix/store/fake-mesa/share");

    QByteArray out;
    QString err;
    expect(CredentialBackends::runSubprocess(envScript, {}, out, err), QStringLiteral("env-dump runs as a password manager CLI"));
    auto const env = HostEnvironmentTest::parseEnvDump(out);
    for (QString const& name : kRavelOnlyGlVariables)
        expect(!env.contains(name), QStringLiteral("password manager CLI does not get %1").arg(name));
    expect(env.value(QStringLiteral("XDG_DATA_DIRS")) == QStringLiteral("/usr/share/user-own"),
        QStringLiteral("password manager CLI gets the user's own XDG_DATA_DIRS (got %1)").arg(env.value(QStringLiteral("XDG_DATA_DIRS"))));
    expect(env.contains(QStringLiteral("PATH")), QStringLiteral("password manager CLI still gets the rest of the environment"));

    HostEnvironment::resetForTesting();
    if (hadXdg)
        qputenv("XDG_DATA_DIRS", oldXdg);
    else
        qunsetenv("XDG_DATA_DIRS");
    expect(CredentialBackends::runSubprocess(envScript, {}, out, err) && out.contains("PATH="),
        QStringLiteral("with nothing changed, the CLI gets Ravel's own environment"));
}

void testSecretServiceMetadataOnlyIndexingAndSingleFetch()
{
    auto* cfg = Ravel::RavelConfig::instance();
    cfg->setCredentialsEnabled(true);
    cfg->setCredentialsProvider(QStringLiteral("secret-service"));

    auto mockSs = std::make_shared<MockSecretServiceClient>();
    Ravel::SecretServiceItemMeta ghItem;
    ghItem.objectPath = QStringLiteral("/org/freedesktop/secrets/collection/login/1");
    ghItem.label = QStringLiteral("GitHub");
    ghItem.attributes.insert(QStringLiteral("domain"), QStringLiteral("github.com"));
    ghItem.attributes.insert(QStringLiteral("username"), QStringLiteral("erik@example.com"));

    Ravel::SecretServiceItemMeta lockedItem;
    lockedItem.objectPath = QStringLiteral("/org/freedesktop/secrets/collection/login/2");
    lockedItem.label = QStringLiteral("Locked Vault Item");
    lockedItem.attributes.insert(QStringLiteral("domain"), QStringLiteral("github.com"));
    lockedItem.attributes.insert(QStringLiteral("username"), QStringLiteral("locked@example.com"));
    lockedItem.locked = true;

    mockSs->items = { ghItem, lockedItem };
    mockSs->secrets.insert(ghItem.objectPath, QByteArrayLiteral("KeyringSecret!99"));
    mockSs->lockedPaths.insert(lockedItem.objectPath);

    Ravel::CredentialManager mgr(false);
    mgr.setSearchPathsForTesting({});
    mgr.setSecretServiceClientForTesting(mockSs);
    expect(waitUntil([&]() {
        return mgr.activeProviderId() == QStringLiteral("secret-service")
            && mgr.providerStatusText().contains(QStringLiteral("ready"));
    }),
        QStringLiteral("M4: direct D-Bus Secret Service becomes active without secret-tool binary"));

    int gotTab = -1;
    QVariantList gotEntries;
    QObject::connect(&mgr, &Ravel::CredentialManager::originQueryReady,
        [&](int tid, QString const&, QVariantList const& entries, QString const&) {
            gotTab = tid;
            gotEntries = entries;
        });

    // Indexing MUST call SearchItems+GetAll ONLY and call GetSecret 0 times!
    mgr.queryForOrigin(QStringLiteral("https://github.com/login"), 50);
    expect(waitUntil([&]() { return gotTab == 50; }), QStringLiteral("M4: Secret Service origin query completes"));
    expect(gotEntries.size() == 2
            && mockSs->searchCalls.load() == 1
            && mockSs->getSecretCalls.load() == 0,
        QStringLiteral("M4: Secret Service indexing called SearchItems+GetAll ONLY and GetSecret 0 times"));

    // Explicit fill fetches ONLY the single selected object path!
    QString filledUser;
    QString filledPw;
    mgr.setFillTabCallback([&](int, QString const&, std::shared_ptr<Ravel::CredentialSecret> s, bool, QString const&, QString const&, Ravel::CredentialManager::FillDone done) {
        filledUser = s->username.view().toString();
        filledPw = s->password.view().toString();
        done(Ravel::CredentialManager::FillOutcome::Succeeded, {});
    });
    bool ssSucceeded = false;
    QObject::connect(&mgr, &Ravel::CredentialManager::autofillSucceeded,
        [&](int tid, QString const&, bool) {
            if (tid == 50)
                ssSucceeded = true;
        });
    mgr.fillCredential(50, QStringLiteral("https://github.com"), QStringLiteral("secret-service"), ghItem.objectPath, false, QStringLiteral("username"));
    expect(waitUntil([&]() { return ssSucceeded; }), QStringLiteral("M4: explicit Secret Service fill succeeds"));
    expect(mockSs->getSecretCalls.load() == 1
            && mockSs->lastFetchedPath == ghItem.objectPath
            && filledUser == QStringLiteral("erik@example.com")
            && filledPw == QStringLiteral("KeyringSecret!99"),
        QStringLiteral("M4: explicit fill called GetSecret exactly 1 time for selected object path only"));

    // Locked item fails gracefully with plain-English unlock message
    QString lockedErr;
    QObject::connect(&mgr, &Ravel::CredentialManager::autofillFailed,
        [&](int tid, QString const& err) {
            if (tid == 50)
                lockedErr = err;
        });
    mgr.fillCredential(50, QStringLiteral("https://github.com"), QStringLiteral("secret-service"), lockedItem.objectPath, false, QStringLiteral("username"));
    expect(waitUntil([&]() { return !lockedErr.isEmpty(); }), QStringLiteral("M4: locked item emits clean failure"));
    expect(lockedErr.contains(QStringLiteral("locked"), Qt::CaseInsensitive),
        QStringLiteral("M4: locked item error explains unlocking keyring cleanly"));

    cfg->setCredentialsProvider(QStringLiteral("auto"));
}

void testProviderChangeDuringIndex()
{
    auto* cfg = Ravel::RavelConfig::instance();
    cfg->setCredentialsEnabled(true);
    cfg->setCredentialsProvider(QStringLiteral("secret-service"));
    QString const url = QStringLiteral("https://github.com/login");
    QTemporaryDir bin;
    writeExecutable(bin.filePath(QStringLiteral("op")),
        "#!/bin/sh\nprintf '[{\"id\":\"op-1\",\"title\":\"New\",\"urls\":[{\"href\":\"https://github.com\"}]}]'\n");
    auto old = std::make_shared<MockSecretServiceClient>();
    Ravel::SecretServiceItemMeta item;
    item.objectPath = QStringLiteral("/org/freedesktop/secrets/collection/login/1");
    item.label = QStringLiteral("Old");
    item.attributes.insert(QStringLiteral("domain"), QStringLiteral("github.com"));
    old->items = { item };
    old->pauseSearch = true;

    Ravel::CredentialManager mgr(false);
    mgr.setSecretServiceClientForTesting(old);
    mgr.setSearchPathsForTesting({ bin.path() });
    expect(waitUntil([&] { return mgr.providerStatusText().contains(QStringLiteral("ready")); }),
        QStringLiteral("RAV-464 isolated providers detected"));
    QMap<int, QVariantList> replies;
    int answers = 0;
    QObject::connect(&mgr, &Ravel::CredentialManager::originQueryReady,
        [&](int tab, QString const&, QVariantList const& entries, QString const&) {
            ++answers;
            replies.insert(tab, entries);
        });
    auto const releaseAndDrain = [&] {
        old->resumeSearch.release();
        expect(waitUntil([&] { return mgr.workersIdleForTesting(); }),
            QStringLiteral("RAV-464 old worker returned"));
        QCoreApplication::sendPostedEvents(&mgr, QEvent::MetaCall);
    };

    mgr.queryForOrigin(url, 81);
    expect(waitUntil([&] { return mgr.indexing() && old->searchCalls.load() == 1; }),
        QStringLiteral("RAV-464 old provider is still indexing"));
    cfg->setCredentialsProvider(QStringLiteral("1password"));
    expect(!mgr.indexing() && !mgr.hasIndex() && replies.contains(81) && replies.value(81).isEmpty(),
        QStringLiteral("RAV-464 switch cancels outstanding queries without revealing old logins"));
    mgr.queryForOrigin(url, 82);
    expect(waitUntil([&] { return replies.contains(82); })
            && replies.value(82).size() == 1
            && replies.value(82).first().toMap().value(QStringLiteral("providerId")).toString() == QStringLiteral("1password"),
        QStringLiteral("RAV-464 replacement provider answers before the old one returns"));
    releaseAndDrain();
    mgr.queryForOrigin(url, 83);
    expect(answers == 3 && replies.value(83) == replies.value(82) && !replies.value(83).isEmpty(),
        QStringLiteral("RAV-464 stale completion neither replaces the cache nor replies twice"));

    cfg->setCredentialsProvider(QStringLiteral("secret-service"));
    mgr.queryForOrigin(url, 84);
    expect(waitUntil([&] { return mgr.indexing() && old->searchCalls.load() == 2; }),
        QStringLiteral("RAV-464 disabling during an active search"));
    cfg->setCredentialsEnabled(false);
    releaseAndDrain();
    expect(!mgr.indexing() && !mgr.hasIndex() && mgr.indexedCount() == 0
            && answers == 4 && replies.contains(84) && replies.value(84).isEmpty(),
        QStringLiteral("RAV-464 disabling discards a late result and settles the pending query once"));
    cfg->setCredentialsEnabled(true);
    cfg->setCredentialsProvider(QStringLiteral("auto"));
}

void testCredentialWorkerExceptions()
{
    auto* cfg = Ravel::RavelConfig::instance();
    cfg->setCredentialsEnabled(true);
    cfg->setCredentialsProvider(QStringLiteral("secret-service"));
    auto client = std::make_shared<MockSecretServiceClient>();
    client->throwOnDetection = true;
    Ravel::CredentialManager mgr(false);
    mgr.setSecretServiceClientForTesting(client);
    mgr.setSearchPathsForTesting({});
    QString const url = QStringLiteral("https://github.com/login");
    QMap<int, QString> errors;
    int answers = 0;
    QObject::connect(&mgr, &Ravel::CredentialManager::originQueryReady,
        [&](int tab, QString const&, QVariantList const& entries, QString const& status) {
            ++answers;
            expect(entries.isEmpty() && !status.contains(QStringLiteral("private")),
                QStringLiteral("RAV-464 worker exceptions return no entries or private details"));
            errors.insert(tab, status);
        });
    mgr.queryForOrigin(url, 91);
    expect(waitUntil([&] { return errors.contains(91); }) && !errors.value(91).isEmpty()
            && !mgr.indexing() && !mgr.hasIndex(),
        QStringLiteral("RAV-464 detection exception answers its waiting query"));

    mgr.queryForOrigin(url, 95);
    expect(errors.contains(95) && !errors.value(95).isEmpty(),
        QStringLiteral("RAV-464 a failed detection leaves no queries waiting on the dead worker"));

    client->throwOnDetection = false;
    client->throwOnSearch = true;
    mgr.retryForOrigin(url, 92);
    mgr.queryForOrigin(url, 93);
    expect(waitUntil([&] { return errors.contains(92) && errors.contains(93); })
            && !errors.value(92).isEmpty() && errors.value(92) == errors.value(93)
            && !mgr.indexing() && !mgr.hasIndex() && mgr.lastIndexError() == errors.value(92)
            && client->searchCalls.load() == 1,
        QStringLiteral("RAV-464 indexing exception clears busy state and answers both pending queries"));

    client->throwOnSearch = false;
    mgr.retryForOrigin(url, 94);
    expect(waitUntil([&] { return errors.contains(94); }) && answers == 5
            && mgr.hasIndex() && !mgr.indexing() && mgr.lastIndexError().isEmpty()
            && client->searchCalls.load() == 2,
        QStringLiteral("RAV-464 explicit retry succeeds immediately after a worker exception"));
    cfg->setCredentialsProvider(QStringLiteral("auto"));
}

void testCredentialManagerDetectionAndSecurityFlow()
{
    QTemporaryDir sandbox;
    QString const cfgPath = sandbox.filePath(QStringLiteral("config.toml"));
    QString const themePath = sandbox.filePath(QStringLiteral("theme.toml"));

    auto* cfg = Ravel::RavelConfig::instance();
    cfg->loadFromPaths(cfgPath, themePath, false);
    cfg->setPersistenceEnabled(true);
    cfg->setCredentialsEnabled(true);
    cfg->setCredentialsFillTotp(true);
    cfg->setCredentialsProvider(QStringLiteral("auto"));
    cfg->flushPendingWrites();

    // 1. Provider auto-detection priority: 1password > bitwarden > keepassxc > secret-service > pass
    {
        QTemporaryDir fakeBin;
        writeExecutable(fakeBin.filePath(QStringLiteral("pass")), "#!/bin/sh\nexit 0\n");

        Ravel::CredentialManager mgr(false);
        mgr.setSecretServiceAvailableForTesting(true);
        mgr.setSearchPathsForTesting({ fakeBin.path() });
        expect(waitUntil([&]() { return mgr.activeProviderId() == QStringLiteral("secret-service"); }),
            QStringLiteral("auto selects secret-service over pass when both available"));

        writeExecutable(fakeBin.filePath(QStringLiteral("rbw")), "#!/bin/sh\nexit 0\n");
        mgr.refreshProviders();
        expect(waitUntil([&]() { return mgr.activeProviderId() == QStringLiteral("bitwarden"); }),
            QStringLiteral("auto prefers bitwarden over secret-service"));

        writeExecutable(fakeBin.filePath(QStringLiteral("op")), "#!/bin/sh\nexit 0\n");
        mgr.refreshProviders();
        expect(waitUntil([&]() { return mgr.activeProviderId() == QStringLiteral("1password"); }),
            QStringLiteral("auto prefers 1password highest when op is installed"));

        // S3: Unrelated config changes must NOT emit spurious duplicate providersChanged signals
        int providerChangeSignals = 0;
        QObject::connect(&mgr, &Ravel::CredentialManager::providersChanged, [&]() {
            ++providerChangeSignals;
        });
        cfg->setWindowRadius(12);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        expect(providerChangeSignals == 0,
            QStringLiteral("S3: unrelated RavelConfig change emits 0 spurious providersChanged signals"));
    }

    // 2. Injectable test backend: indexing, TTL cache, on-demand secret fetch, M3 fill_totp gating,
    //    S1 spoofed/mismatched itemId rejection, navigation-race abort, leading-dash guard, zero disk secrets!
    {
        auto mock = std::make_shared<MockCredentialBackend>();
        Ravel::CredentialEntry ghEntry;
        ghEntry.providerId = QStringLiteral("1password");
        ghEntry.providerName = QStringLiteral("1Password");
        ghEntry.itemId = QStringLiteral("gh-1");
        ghEntry.title = QStringLiteral("GitHub");
        ghEntry.username = QStringLiteral("alice@example.com");
        ghEntry.hosts = { QStringLiteral("github.com") };
        ghEntry.hasTotp = true;

        Ravel::CredentialEntry bankEntry;
        bankEntry.providerId = QStringLiteral("1password");
        bankEntry.providerName = QStringLiteral("1Password");
        bankEntry.itemId = QStringLiteral("bank-99");
        bankEntry.title = QStringLiteral("Other Bank");
        bankEntry.username = QStringLiteral("bank@example.com");
        bankEntry.hosts = { QStringLiteral("otherbank.com") };
        bankEntry.hasTotp = true;

        mock->entries = { ghEntry, bankEntry };
        QString const secretPw = QStringLiteral("TopSecret_NEVER_ON_DISK_\"'\\$;");
        QString const secretTotp = QStringLiteral("987654");
        mock->usernames.insert(QStringLiteral("gh-1"), QStringLiteral("alice@example.com"));
        mock->passwords.insert(QStringLiteral("gh-1"), secretPw);
        mock->totps.insert(QStringLiteral("gh-1"), secretTotp);
        mock->usernames.insert(QStringLiteral("bank-99"), QStringLiteral("bank@example.com"));
        mock->passwords.insert(QStringLiteral("bank-99"), QStringLiteral("BankSecret"));

        Ravel::CredentialManager mgr(false);
        mgr.setTestProviderForTesting(mock);

        // Plain HTTP internet origin must be refused without fetching index
        int gotTab = -1;
        QString gotOrigin;
        QVariantList gotEntries;
        QObject::connect(&mgr, &Ravel::CredentialManager::originQueryReady,
            [&](int tabId, QString const& origin, QVariantList const& entries, QString const&) {
                gotTab = tabId;
                gotOrigin = origin;
                gotEntries = entries;
            });

        mgr.queryForOrigin(QStringLiteral("http://github.com/login"), 10);
        expect(gotTab == 10 && gotOrigin.isEmpty() && gotEntries.isEmpty() && mock->listCalls.load() == 0,
            QStringLiteral("plain http://github.com is refused without querying backend"));

        // HTTPS subdomain matches apex entry and caches metadata
        gotTab = -1;
        mgr.queryForOrigin(QStringLiteral("https://app.github.com/login"), 11);
        expect(waitUntil([&]() { return gotTab == 11; }), QStringLiteral("HTTPS origin query completes"));
        expect(gotOrigin == QStringLiteral("https://app.github.com")
                && gotEntries.size() == 1
                && mock->listCalls.load() == 1
                && mock->fetchCalls.load() == 0,
            QStringLiteral("indexing returns metadata only without fetching any secret"));

        // Second query hits 5-minute TTL cache (zero extra listEntries call)
        gotTab = -1;
        mgr.queryForOrigin(QStringLiteral("https://github.com/session"), 12);
        expect(gotTab == 12 && gotEntries.size() == 1 && mock->listCalls.load() == 1,
            QStringLiteral("second origin query serves from warm in-memory TTL cache"));

        // On-demand normal login fill succeeds, delivers exact password, and NEVER transmits totp (M3)!
        QString currentTabUrl = QStringLiteral("https://github.com/login");
        QString filledPw;
        QString filledTotp;
        QString receivedFieldKind;
        QString receivedFieldToken;
        mgr.setFillTabCallback([&](int, QString const& expectedOrigin, std::shared_ptr<Ravel::CredentialSecret> s, bool totpOnly, QString const& fieldKind, QString const& fieldToken, Ravel::CredentialManager::FillDone done) {
            if (!Ravel::CredentialMatcher::originsMatchExactly(currentTabUrl, expectedOrigin)) {
                done(Ravel::CredentialManager::FillOutcome::AbortedOriginMismatch, QStringLiteral("Origin navigated away"));
                return;
            }
            receivedFieldToken = fieldToken;
            receivedFieldKind = fieldKind;
            filledTotp = s->totp.view().toString();
            if (!totpOnly)
                filledPw = s->password.view().toString();
            // The page answers later, and RAV-316: only its first answer counts.
            QTimer::singleShot(30, [done] {
                done(Ravel::CredentialManager::FillOutcome::Succeeded, {});
                done(Ravel::CredentialManager::FillOutcome::Failed, {});
            });
        });

        bool succeeded = false;
        QString succeededHost;
        QObject::connect(&mgr, &Ravel::CredentialManager::autofillSucceeded,
            [&](int, QString const& host, bool) {
                succeeded = true;
                succeededHost = host;
            });
        mgr.fillCredential(12, QStringLiteral("https://github.com"), QStringLiteral("1password"), QStringLiteral("gh-1"), false, QStringLiteral("password"), QStringLiteral("2:7:2:9"));
        expect(waitUntil([&]() { return !filledPw.isEmpty(); }) && !succeeded,
            QStringLiteral("RAV-316: a fill is not called done before the page has answered"));
        expect(waitUntil([&]() { return succeeded; }), QStringLiteral("explicit fillCredential succeeds"));
        expect(receivedFieldToken == QStringLiteral("2:7:2:9"), QStringLiteral("RAV-316: the frame of the login box reaches the fill"));
        expect(filledPw == secretPw
                && filledTotp.isEmpty()
                && receivedFieldKind == QStringLiteral("password")
                && succeededHost == QStringLiteral("github.com")
                && mock->fetchCalls.load() == 1,
            QStringLiteral("M3/M1: normal login fill passes explicit fieldKind and never transmits totp"));

        // M3: credentials.fill_totp == false refuses TOTP fill without calling backend
        cfg->setCredentialsFillTotp(false);
        int const callsBeforeTotpOff = mock->fetchCalls.load();
        bool totpDenied = false;
        QObject::connect(&mgr, &Ravel::CredentialManager::autofillFailed,
            [&](int, QString const& err) {
                if (err.contains(QStringLiteral("turned off"), Qt::CaseInsensitive))
                    totpDenied = true;
            });
        mgr.fillCredential(12, QStringLiteral("https://github.com"), QStringLiteral("1password"), QStringLiteral("gh-1"), true, QStringLiteral("otp"));
        expect(totpDenied && mock->fetchCalls.load() == callsBeforeTotpOff,
            QStringLiteral("M3: fill_totp == false refuses TOTP fill without invoking backend"));
        cfg->setCredentialsFillTotp(true);

        // S1: Spoofed non-existent itemId and cross-domain cached itemId are both rejected in C++ without fetchSecret
        int const callsBeforeSpoof = mock->fetchCalls.load();
        int spoofAborts = 0;
        QObject::connect(&mgr, &Ravel::CredentialManager::autofillAborted,
            [&](int, QString const&) { ++spoofAborts; });
        mgr.fillCredential(12, QStringLiteral("https://github.com"), QStringLiteral("1password"), QStringLiteral("spoofed-id"), false, QStringLiteral("username"));
        mgr.fillCredential(12, QStringLiteral("https://github.com"), QStringLiteral("1password"), QStringLiteral("bank-99"), false, QStringLiteral("username"));
        expect(spoofAborts == 2 && mock->fetchCalls.load() == callsBeforeSpoof,
            QStringLiteral("S1: spoofed & cross-origin itemIds rejected in C++ before calling backend"));

        // Navigation-race abort: tab navigates to attacker origin before fill
        currentTabUrl = QStringLiteral("https://evil.example.com/phish");
        filledPw.clear();
        int const abortsBeforeNav = spoofAborts;
        mgr.fillCredential(12, QStringLiteral("https://github.com"), QStringLiteral("1password"), QStringLiteral("gh-1"), false, QStringLiteral("username"));
        expect(waitUntil([&]() { return spoofAborts > abortsBeforeNav; }),
            QStringLiteral("navigation-race origin change aborts fill"));
        expect(filledPw.isEmpty(), QStringLiteral("aborted fill never delivers secret"));

        // Leading-dash itemId rejected before calling backend
        int const callsBeforeBadId = mock->fetchCalls.load();
        bool failedBadId = false;
        QObject::connect(&mgr, &Ravel::CredentialManager::autofillFailed,
            [&](int, QString const&) { failedBadId = true; });
        mgr.fillCredential(12, QStringLiteral("https://github.com"), QStringLiteral("1password"), QStringLiteral("--evil-flag"), false, QStringLiteral("username"));
        expect(failedBadId && mock->fetchCalls.load() == callsBeforeBadId,
            QStringLiteral("leading-dash itemId rejected without invoking backend"));

        // Verify ZERO secrets exist anywhere on disk in sandbox
        cfg->flushPendingWrites();
        QDirIterator it(sandbox.path(), QDir::Files, QDirIterator::Subdirectories);
        bool leakedToDisk = false;
        while (it.hasNext()) {
            QFile f(it.next());
            if (f.open(QIODevice::ReadOnly)) {
                QByteArray const bytes = f.readAll();
                if (bytes.contains(secretPw.toUtf8()) || bytes.contains(secretTotp.toUtf8()))
                    leakedToDisk = true;
            }
        }
        expect(!leakedToDisk, QStringLiteral("zero plaintext secrets written anywhere on disk"));
    }
}

void testFramesAndSites()
{
    using Matcher = Ravel::CredentialMatcher;
    using Trust = Matcher::FrameTrust;
    struct Case {
        char const* page;
        char const* url;
        char const* origin;
        Trust trust;
    };
    Case const cases[] = {
        { "https://www.bank.com", "https://www.bank.com/login", "https://www.bank.com", Trust::Allowed },
        { "https://www.bank.com", "https://secure.bank.com/box?x=1", "https://secure.bank.com", Trust::Allowed },
        { "https://www.bank.com", "https://secure.bank.com:8443/", "https://secure.bank.com:8443", Trust::Allowed },
        { "https://www.bank.co.uk", "https://login.bank.co.uk/", "https://login.bank.co.uk", Trust::Allowed },
        { "http://127.0.0.1:8001", "http://127.0.0.1:8002/", "http://127.0.0.1:8002", Trust::Allowed },
        // String endings are not sites.
        { "https://www.bank.com", "https://evilbank.com/", "https://evilbank.com", Trust::OtherSite },
        { "https://bank.com", "https://bank.com.evil.net/", "https://bank.com.evil.net", Trust::OtherSite },
        { "https://a.co.uk", "https://b.co.uk/", "https://b.co.uk", Trust::OtherSite },
        { "https://alice.github.io", "https://bob.github.io/", "https://bob.github.io", Trust::OtherSite },
        { "https://alice.pages.dev", "https://bob.pages.dev/", "https://bob.pages.dev", Trust::OtherSite },
        { "https://a.squarespace.com", "https://b.squarespace.com/", "https://b.squarespace.com", Trust::OtherSite },
        { "http://127.0.0.1:8001", "http://127.0.0.2:8001/", "http://127.0.0.2:8001", Trust::OtherSite },
        { "https://localhost:1", "http://localhost:2/", "http://localhost:2", Trust::OtherSite },
        // No https.
        { "https://www.bank.com", "http://www.bank.com/", "http://www.bank.com", Trust::NotSecure },
        { "https://www.bank.com", "http://evil.net/", "http://evil.net", Trust::OtherSite },
        // No site of their own, whatever they inherit or say.
        { "https://www.bank.com", "https://www.bank.com/login", "null", Trust::Unverifiable },
        { "https://www.bank.com", "about:srcdoc", "https://www.bank.com", Trust::Unverifiable },
        { "https://www.bank.com", "about:blank", "https://www.bank.com", Trust::Unverifiable },
        { "https://www.bank.com", "blob:https://www.bank.com/1b2c", "https://www.bank.com", Trust::Unverifiable },
        { "https://www.bank.com", "data:text/html,x", "null", Trust::Unverifiable },
        { "https://www.bank.com", "https://www.bank.com/", "https://secure.bank.com", Trust::Unverifiable },
        { "https://www.bank.com", "", "", Trust::Unverifiable },
        { "http://www.bank.com", "http://www.bank.com/", "http://www.bank.com", Trust::Unverifiable },
    };
    for (Case const& c : cases) {
        expect(Matcher::judgeFrame(QString::fromLatin1(c.page), QString::fromLatin1(c.url), QString::fromLatin1(c.origin)) == c.trust,
            QStringLiteral("RAV-316: frame %1 (origin %2) in %3").arg(QString::fromLatin1(c.url), QString::fromLatin1(c.origin), QString::fromLatin1(c.page)));
    }

    Ravel::CredentialEntry entry;
    entry.itemId = QStringLiteral("bank-1");
    entry.hosts = { QStringLiteral("other.net"), QStringLiteral("https://signin.bank.com/x") };
    auto sibling = [&](char const* page) { return Matcher::siblingHostOfEntry(entry, Matcher::parseEligibleOrigin(QString::fromLatin1(page))); };
    expect(sibling("https://www.bank.com") == QStringLiteral("another subdomain"), QStringLiteral("RAV-316: a sibling host stays private"));
    expect(sibling("https://signin.bank.com").isEmpty(), QStringLiteral("RAV-316: a login that is offered needs no such word"));
    expect(sibling("https://www.bank.net").isEmpty(), QStringLiteral("RAV-316: another site's login is not named"));
    expect(!Matcher::entryMatchesOrigin(entry, Matcher::parseEligibleOrigin(QStringLiteral("https://www.bank.com"))),
        QStringLiteral("RAV-316: a login for a sibling host is still never offered"));
}

void testCredentialsConfigRoundTripAndReset()
{
    QTemporaryDir tmp;
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));

    Ravel::RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);

    expect(cfg.credentialsEnabled()
            && cfg.credentialsProvider() == QStringLiteral("auto")
            && cfg.credentialsInlinePopup()
            && cfg.credentialsFillTotp(),
        QStringLiteral("credentials defaults match spec"));

    cfg.setCredentialsEnabled(false);
    cfg.setCredentialsProvider(QStringLiteral("bitwarden"));
    cfg.setCredentialsInlinePopup(false);
    cfg.setCredentialsFillTotp(false);
    cfg.flushPendingWrites();

    Ravel::RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    expect(reloaded.lastConfigValid()
            && !reloaded.credentialsEnabled()
            && reloaded.credentialsProvider() == QStringLiteral("bitwarden")
            && !reloaded.credentialsInlinePopup()
            && !reloaded.credentialsFillTotp(),
        QStringLiteral("[credentials] round-trips cleanly through config.toml"));

    cfg.resetCategory(QStringLiteral("passwords"));
    cfg.flushPendingWrites();
    expect(cfg.credentialsEnabled()
            && cfg.credentialsProvider() == QStringLiteral("auto")
            && cfg.credentialsInlinePopup()
            && cfg.credentialsFillTotp(),
        QStringLiteral("resetCategory('passwords') restores credentials defaults"));
}

void testIndexFailureRecoveryAndLargeVaultCaps()
{
    using Ravel::CredentialBackends;

    // 1. Verify timeout & stdout cap constants for real-world 1Password desktop auth & large vaults
    expect(CredentialBackends::kOnePasswordTimeoutMs == 25000,
        QStringLiteral("1Password subprocess timeout is 25000ms for desktop/Polkit auth prompts"));
    expect(CredentialBackends::kMaxListStdoutBytes == 8 * 1024 * 1024,
        QStringLiteral("metadata list stdout cap is 8 MiB"));
    expect(CredentialBackends::kMaxSecretStdoutBytes == 256 * 1024,
        QStringLiteral("secret fetch stdout cap is strictly 256 KiB"));

    // 2. Fake `op` binary in temp sandbox: >1.2 MiB list JSON succeeds, >256 KiB secret fetch is rejected
    {
        QTemporaryDir tmp;
        QString const bigListPath = tmp.filePath(QStringLiteral("big-list.json"));
        {
            QByteArray json = "[";
            // Pad entries to exceed 1.2 MiB (> old 1 MiB cap, < new 8 MiB cap)
            QByteArray const pad(400, 'x');
            for (int i = 0; i < 2800; ++i) {
                if (i > 0)
                    json.append(',');
                json.append("{\"id\":\"op-big-");
                json.append(QByteArray::number(i));
                json.append("\",\"title\":\"Obsidian ");
                json.append(pad);
                json.append("\",\"additional_information\":\"user@obsidian.md\",\"urls\":[{\"href\":\"https://obsidian.md/account\"}]}");
            }
            json.append("]");
            QFile f(bigListPath);
            expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate), QStringLiteral("write big-list.json"));
            f.write(json);
            f.close();
        }
        QString const fakeOp = tmp.filePath(QStringLiteral("op"));
        QByteArray const script = QByteArrayLiteral("#!/bin/sh\n"
                                                    "if [ \"$1\" = \"item\" ] && [ \"$2\" = \"list\" ]; then\n"
                                                    "  cat \"")
            + QFile::encodeName(bigListPath)
            + QByteArrayLiteral("\"\n"
                                "  exit 0\n"
                                "fi\n"
                                "if [ \"$1\" = \"item\" ] && [ \"$2\" = \"get\" ]; then\n"
                                "  head -c 300000 /dev/zero | tr '\\0' 'A'\n"
                                "  exit 0\n"
                                "fi\n"
                                "exit 1\n");
        writeExecutable(fakeOp, script);

        QVector<Ravel::CredentialEntry> bigEntries;
        QString err;
        expect(CredentialBackends::listEntriesForBackend(QStringLiteral("1password"), fakeOp, bigEntries, err),
            QStringLiteral("1Password metadata list >1.2 MiB succeeds under 8 MiB cap"));
        expect(bigEntries.size() == 2800,
            QStringLiteral("1Password large vault parser returned all 2800 entries"));

        Ravel::CredentialSecret oversizeSecret;
        expect(!CredentialBackends::fetchSecretForBackend(
                   QStringLiteral("1password"),
                   fakeOp,
                   QStringLiteral("op-big-1"),
                   false,
                   QStringLiteral("user@obsidian.md"),
                   oversizeSecret,
                   err),
            QStringLiteral("1Password secret fetch >256 KiB is rejected cleanly"));
        expect(!oversizeSecret.hasLoginSecret() && err.contains(QStringLiteral("256 KiB")),
            QStringLiteral("oversized secret fetch wipes secret and reports 256 KiB safety limit"));
    }

    // 3. Automatic recovery after initial failed index (1Password unlocked after Ravel started)
    {
        auto* cfg = Ravel::RavelConfig::instance();
        cfg->setCredentialsEnabled(true);
        cfg->setCredentialsProvider(QStringLiteral("auto"));

        auto mock = std::make_shared<MockCredentialBackend>();
        Ravel::CredentialEntry obsEntry;
        obsEntry.providerId = QStringLiteral("1password");
        obsEntry.providerName = QStringLiteral("1Password");
        obsEntry.itemId = QStringLiteral("obs-1");
        obsEntry.title = QStringLiteral("Obsidian");
        obsEntry.username = QStringLiteral("reader@example.com");
        obsEntry.hosts = { QStringLiteral("obsidian.md") };
        mock->entries = { obsEntry };
        mock->failList.store(true);

        Ravel::CredentialManager mgr(false);
        mgr.setTestProviderForTesting(mock);
        mgr.setFailureBackoffMsForTesting(80);

        int gotTab = -1;
        QVariantList gotEntries;
        QString gotStatus;
        QObject::connect(&mgr, &Ravel::CredentialManager::originQueryReady,
            [&](int tabId, QString const&, QVariantList const& entries, QString const& status) {
                gotTab = tabId;
                gotEntries = entries;
                gotStatus = status;
            });

        // Initial query while 1Password is locked fails cleanly and updates exposed properties
        int indexUpdatedCount = 0;
        QObject::connect(&mgr, &Ravel::CredentialManager::indexUpdated, [&]() { ++indexUpdatedCount; });

        mgr.queryForOrigin(QStringLiteral("https://obsidian.md/account"), 70);
        expect(waitUntil([&]() { return gotTab == 70; }), QStringLiteral("failed initial index delivers error"));
        expect(gotEntries.isEmpty() && gotStatus.contains(QStringLiteral("locked")) && mock->listCalls.load() == 1,
            QStringLiteral("failed initial index records error and invokes listEntries once"));
        expect(!mgr.hasIndex() && mgr.indexedCount() == 0 && mgr.lastIndexError().contains(QStringLiteral("locked"))
                && indexUpdatedCount >= 1,
            QStringLiteral("CredentialManager exposes hasIndex=false, indexedCount=0, and lastIndexError reactively on failure"));

        // Immediate retry inside backoff window returns error without spamming backend
        gotTab = -1;
        gotStatus.clear();
        mgr.queryForOrigin(QStringLiteral("https://obsidian.md/account"), 71);
        expect(gotTab == 71 && gotEntries.isEmpty() && mock->listCalls.load() == 1,
            QStringLiteral("consecutive query inside failure backoff window does not spam backend"));

        // Simulate user unlocking 1Password, wait for backoff window to elapse, and trigger next probe
        mock->failList.store(false);
        QThread::msleep(100);
        gotTab = -1;
        gotEntries.clear();
        gotStatus.clear();
        mgr.queryForOrigin(QStringLiteral("https://obsidian.md/account"), 72);
        expect(waitUntil([&]() { return gotTab == 72; }), QStringLiteral("post-backoff query automatically re-indexes"));
        expect(gotEntries.size() == 1 && mock->listCalls.load() == 2 && gotStatus.isEmpty(),
            QStringLiteral("CredentialManager automatically recovers after failed index and returns matching login"));
        expect(mgr.hasIndex() && mgr.indexedCount() == 1 && mgr.lastIndexError().isEmpty(),
            QStringLiteral("CredentialManager exposes hasIndex=true, indexedCount=1, and empty lastIndexError on recovery"));

        // Also verify 0-entries-with-error recovery
        mock->emptyWithError.store(true);
        mgr.refreshIndex();
        expect(waitUntil([&]() { return !mgr.indexing() && mock->listCalls.load() == 3; }),
            QStringLiteral("explicit refreshIndex runs even with warm cache"));
        mock->emptyWithError.store(false);
        QThread::msleep(100);
        gotTab = -1;
        gotEntries.clear();
        mgr.queryForOrigin(QStringLiteral("https://obsidian.md/account"), 73);
        expect(waitUntil([&]() { return gotTab == 73; }), QStringLiteral("0-entries-with-error recovers after backoff"));
        expect(gotEntries.size() == 1 && mock->listCalls.load() == 4,
            QStringLiteral("CredentialManager recovers from 0-entries-with-error state automatically"));
    }

    // 4. Async Refresh race: refreshProviders() followed synchronously by refreshIndex() queues index until detection completes
    {
        QTemporaryDir fakeBin;
        QString const fakeOp = fakeBin.filePath(QStringLiteral("op"));
        writeExecutable(
            fakeOp,
            "#!/bin/sh\n"
            "printf '[{\"id\":\"5yjea5vqq5h6tp0rgkm3wzr74a\",\"title\":\"Obsidian\",\"additional_information\":\"a@b.c\",\"urls\":[{\"url\":\"https://obsidian.md\"}]}]'\n");

        auto* cfg = Ravel::RavelConfig::instance();
        cfg->setCredentialsEnabled(true);
        cfg->setCredentialsProvider(QStringLiteral("auto"));

        Ravel::CredentialManager mgr(false);
        mgr.setSecretServiceAvailableForTesting(false);
        mgr.setSearchPathsForTesting({ fakeBin.path() });
        // Immediately call refreshIndex() while refreshProviders() is still in flight (exact SettingsPasswords.qml Refresh button sequence)
        mgr.refreshIndex();
        expect(waitUntil([&]() {
            return mgr.activeProviderId() == QStringLiteral("1password")
                && !mgr.indexing()
                && mgr.hasIndex()
                && mgr.indexedCount() == 1
                && mgr.lastIndexError().isEmpty();
        }),
            QStringLiteral("refreshProviders() + synchronous refreshIndex() queues and completes indexing cleanly"));
    }
}

// ---- RAV-270 ----

// What op 2.40 really wrote when 1Password hung up on it (Dec 22 2026), and its other answers.
char const* const kOpRefused = "[ERROR] 2026/12/22 19:52:56 connecting to desktop app: connection reset, make sure 1Password CLI is "
                               "installed correctly, then open the 1Password app, select 1Password > Settings > Developer and make sure "
                               "the 'Integrate with 1Password CLI' setting is turned on.";

// "session terminal group parent" of a process, from /proc: what 1Password can tell about who runs op.
QByteArray whoIs(pid_t pid)
{
    QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
    if (!stat.open(QIODevice::ReadOnly))
        return "gone";
    QByteArray const line = stat.readAll();
    QList<QByteArray> const fields = line.mid(line.lastIndexOf(')') + 2).split(' ');
    return fields.size() < 5 ? QByteArray("?") : fields.at(3) + ' ' + fields.at(4) + ' ' + fields.at(2) + ' ' + fields.at(1);
}

// A stand-in op that only answers in a session with a terminal and its first process still there. The
// real one got no answer from 1Password's app without these, and did with them.
QByteArray sessionCheckingOp()
{
    return QByteArrayLiteral("#!/bin/sh\n"
                             "read -r pid name state ppid pgrp session tty rest < /proc/$$/stat\n"
                             "if [ ! -e \"/proc/$session/stat\" ] || [ \"$tty\" = 0 ]; then\n"
                             "  echo \"")
        + kOpRefused
        + QByteArrayLiteral("\" >&2\n"
                            "  exit 1\n"
                            "fi\n"
                            "printf '[{\"id\":\"op-1\",\"title\":\"X\",\"additional_information\":\"a@b.c\",\"urls\":[{\"href\":\"https://x.com\"}]}]'\n");
}

// Stands in for Ravel: asks op, writes down how that went, then restarts itself RESTARTS times.
int runPretendRavel(QString const& dir, int restarts)
{
    pid_t const startedBy = ::getppid();
    QThread::msleep(150); // the Ravel before this one has ended
    QVector<Ravel::CredentialEntry> entries;
    QString err;
    bool const ok = Ravel::CredentialBackends::listEntriesForBackend(
        QStringLiteral("1password"), dir + QStringLiteral("/op"), entries, err);
    QFile log(dir + QStringLiteral("/log"));
    if (!log.open(QIODevice::Append))
        return 1;
    log.write((ok && ::getppid() == startedBy ? "ok " : "REFUSED ") + whoIs(::getpid()) + '\n');
    log.close();
    if (restarts == 0)
        return 0;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("RAVEL_TEST_PRETEND_RAVEL"), QStringLiteral("%1").arg(restarts - 1));
    return Ravel::HostEnvironment::startReplacement(QCoreApplication::applicationFilePath(), env) ? 0 : 1;
}

// Stands in for the desktop: the first process of a session with a terminal, which opens "Ravel" and
// stays until the last one has answered.
int runPretendDesktop(QString const& dir)
{
    int const terminal = ::posix_openpt(O_RDWR | O_NOCTTY);
    if (::setsid() < 0 || terminal < 0 || ::grantpt(terminal) != 0 || ::unlockpt(terminal) != 0
        || ::open(::ptsname(terminal), O_RDWR) < 0) // the first terminal a session opens becomes its own
        return 2;
    qputenv("RAVEL_TEST_PRETEND_RAVEL", "2");
    qputenv("RAVEL_TEST_DIR", QFile::encodeName(dir));
    QProcess ravel;
    ravel.start(QCoreApplication::applicationFilePath(), {});
    QFile log(dir + QStringLiteral("/log"));
    bool const done = waitUntil([&]() { return log.open(QIODevice::ReadOnly) && (log.readAll().count('\n') == 3 || (log.close(), false)); }, 15000);
    ravel.waitForFinished(2000);
    return done ? 0 : 3;
}

// A terminal of its own for the program QProcess is about to start, as the first of a new session.
std::function<void()> withTerminal(int master)
{
    QByteArray const name = (::grantpt(master) == 0 && ::unlockpt(master) == 0) ? QByteArray(::ptsname(master)) : QByteArray();
    return [name]() {
        ::setsid();
        ::open(name.constData(), O_RDWR); // the first terminal a session opens becomes its own
    };
}

// Stands in for a Ravel that restarts itself once, in a terminal that then goes on without it: the
// script that opened it ends ("script"), or the shell takes the terminal back ("shell"). The new one
// must still be there afterwards, whatever it or a tool does with the terminal, and says so in the log.
int runLeftBehindRavel(QString const& dir, QString const& what, bool restarted)
{
    if (!restarted) {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("RAVEL_TEST_RESTARTED"), QStringLiteral("1"));
        env.insert(QStringLiteral("RAVEL_TEST_DIR"), dir);
        env.insert(QStringLiteral("RAVEL_TEST_LEFT_BEHIND"), what);
        return Ravel::HostEnvironment::startReplacement(QCoreApplication::applicationFilePath(), env) ? 0 : 1;
    }
    QByteArray said = "still here";
    pid_t const first = ::getsid(0);
    if (what == QStringLiteral("script")) {
        waitUntil([&]() { return ::kill(first, 0) != 0; }, 10000);
        QThread::msleep(200);
        if (qgetenv("RAVEL_TEST_BYTES") != "caf\xE9")
            said += ", but its environment changed";
    } else {
        int const terminal = ::open("/dev/tty", O_RDWR | O_CLOEXEC);
        waitUntil([&]() { return ::tcgetpgrp(terminal) == first; }, 10000);
        char c = 0;
        struct termios settings {};
        bool const ok = ::tcgetpgrp(terminal) == first && ::read(terminal, &c, 1) < 0 && ::write(terminal, "x", 1) == 1
            && ::tcgetattr(terminal, &settings) == 0 && ::tcsetattr(terminal, TCSANOW, &settings) == 0;
        QVector<Ravel::CredentialEntry> entries;
        QString err;
        if (ok && Ravel::CredentialBackends::listEntriesForBackend(QStringLiteral("1password"), dir + QStringLiteral("/op"), entries, err))
            said += ", op answered";
        // What a program for the user gets to ignore: nothing Ravel ignores for itself.
        Ravel::HostEnvironment::startDetached(QStringLiteral("/bin/sh"),
            { QStringLiteral("-c"), QStringLiteral("grep SigIgn /proc/self/status > '%1/s' && mv '%1/s' '%1/signals'").arg(dir) });
    }
    QFile log(dir + QStringLiteral("/log"));
    return log.open(QIODevice::WriteOnly) && log.write(said + '\n') > 0 ? 0 : 1;
}

// Stands in for an interactive shell: runs "Ravel" in the foreground, takes the terminal back when it
// ends, and stays. Programs in the background may not even write there (stty tostop).
int runPretendShell(QString const& dir)
{
    int const terminal = ::open("/dev/tty", O_RDWR | O_CLOEXEC);
    struct termios settings {};
    if (::tcgetattr(terminal, &settings) != 0)
        return 2;
    settings.c_lflag |= TOSTOP;
    ::tcsetattr(terminal, TCSANOW, &settings);
    QProcess ravel;
    ravel.setChildProcessModifier([terminal]() {
        ::setpgid(0, 0);
        ::signal(SIGTTOU, SIG_IGN);
        ::tcsetpgrp(terminal, ::getpid());
        ::signal(SIGTTOU, SIG_DFL);
    });
    ravel.start(QCoreApplication::applicationFilePath(), { QStringLiteral("--left-behind"), dir, QStringLiteral("shell") });
    if (!ravel.waitForFinished(10000))
        return 3;
    ::signal(SIGTTOU, SIG_IGN);
    ::tcsetpgrp(terminal, ::getpgrp());
    return waitUntil([&]() { return QFile::exists(dir + QStringLiteral("/log")); }, 10000) ? 0 : 4;
}

QByteArray readAll(QString const& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray();
}

void testOnePasswordAfterRavelRestartsItself()
{
    QTemporaryDir tmp;
    writeExecutable(tmp.filePath(QStringLiteral("op")), sessionCheckingOp());
    QProcess desktop;
    desktop.setProcessChannelMode(QProcess::ForwardedChannels);
    desktop.start(QCoreApplication::applicationFilePath(), { QStringLiteral("--pretend-desktop"), tmp.path() });
    qint64 const desktopPid = desktop.processId();
    expect(desktop.waitForFinished(25000) && desktop.exitCode() == 0, QStringLiteral("the pretend desktop ran (exit %1)").arg(desktop.exitCode()));

    QByteArray const log = readAll(tmp.filePath(QStringLiteral("log")));
    QList<QByteArray> const runs = log.split('\n');
    bool const three = runs.size() == 3;
    expect(three && runs.at(0).startsWith("ok " + QByteArray::number(desktopPid) + ' ') && runs.at(0).endsWith(' ' + QByteArray::number(desktopPid)),
        QStringLiteral("opened from the desktop, Ravel gets an answer from op (got '%1')").arg(QString::fromUtf8(log)));
    expect(three && runs.at(1) == runs.at(0), QStringLiteral("after a restart op answers too: same session, terminal, group and parent"));
    expect(three && runs.at(2) == runs.at(0), QStringLiteral("and after a restart of the restarted Ravel"));

    expect(!Ravel::HostEnvironment::startReplacement(tmp.filePath(QStringLiteral("gone")), QProcessEnvironment::systemEnvironment()),
        QStringLiteral("a replacement that can't start says so, so Ravel stays open"));
}

void testRestartWhenTheTerminalGoesOnWithoutRavel()
{
    QString const self = QCoreApplication::applicationFilePath();
    { // A script that ends when Ravel does: the terminal then ends every program in the foreground.
        QTemporaryDir tmp;
        int const master = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
        qputenv("RAVEL_TEST_BYTES", "caf\xE9"); // not valid text, and still the user's own
        QProcess script;
        script.setProcessChannelMode(QProcess::ForwardedChannels);
        script.setChildProcessModifier(withTerminal(master));
        script.start(QStringLiteral("/bin/sh"),
            { QStringLiteral("-c"), QStringLiteral("\"$0\" --left-behind \"$1\" script; true"), self, tmp.path() });
        expect(script.waitForFinished(15000) && script.exitCode() == 0, QStringLiteral("the script ran and ended"));
        waitUntil([&]() { return QFile::exists(tmp.filePath(QStringLiteral("log"))); }, 5000);
        expect(readAll(tmp.filePath(QStringLiteral("log"))) == "still here",
            QStringLiteral("a restarted Ravel outlives the script that opened the first one (got '%1')")
                .arg(QString::fromUtf8(readAll(tmp.filePath(QStringLiteral("log"))))));
        qunsetenv("RAVEL_TEST_BYTES");
        ::close(master);
    }
    { // A shell that takes its terminal back: a program in the background that reads from it is stopped.
        QTemporaryDir tmp;
        writeExecutable(tmp.filePath(QStringLiteral("op")),
            "#!/bin/sh\nread -r answer < /dev/tty\necho question > /dev/tty\n"
            "printf '[{\"id\":\"op-1\",\"title\":\"X\",\"urls\":[{\"href\":\"https://x.com\"}]}]'\n");
        int const master = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
        QProcess shell;
        shell.setProcessChannelMode(QProcess::ForwardedChannels);
        shell.setChildProcessModifier(withTerminal(master));
        shell.start(self, { QStringLiteral("--pretend-shell"), tmp.path() });
        expect(shell.waitForFinished(25000) && shell.exitCode() == 0,
            QStringLiteral("a restarted Ravel in the background goes on when it uses the terminal (exit %1)").arg(shell.exitCode()));
        expect(readAll(tmp.filePath(QStringLiteral("log"))) == "still here, op answered",
            QStringLiteral("and when op asks a question there (got '%1')").arg(QString::fromUtf8(readAll(tmp.filePath(QStringLiteral("log"))))));
        waitUntil([&]() { return QFile::exists(tmp.filePath(QStringLiteral("signals"))); }, 5000);
        QByteArray const ignored = readAll(tmp.filePath(QStringLiteral("signals"))).split('\t').last();
        bool isNumber = false;
        quint64 const mask = ignored.toULongLong(&isNumber, 16);
        quint64 const ours = (1ull << (SIGHUP - 1)) | (1ull << (SIGTTIN - 1)) | (1ull << (SIGTTOU - 1));
        expect(isNumber && (mask & ours) == 0, QStringLiteral("a program it starts for the user ignores none of that (SigIgn '%1')").arg(QString::fromLatin1(ignored)));
        ::close(master);
    }
}

QMutex g_logMutex;
QString g_log;

void testPlainMessagesNeverRawToolText()
{
    using Ravel::CredentialBackends;
    QTemporaryDir tmp;

    struct Case {
        QString provider;
        QByteArray toolText;
        QString says; // in the message
        QString nextStep;
    };
    QString const again = QStringLiteral("try again");
    QVector<Case> const cases = {
        { QStringLiteral("1password"), kOpRefused, QStringLiteral("turned Ravel away"), QStringLiteral("close Ravel and open it again") },
        { QStringLiteral("1password"), "[ERROR] 2026/12/22 19:52:56 connecting to desktop app: cannot connect to 1Password app, make sure it is running",
            QStringLiteral("1Password isn't running"), again },
        { QStringLiteral("1password"), "[ERROR] 2026/12/22 19:52:56 error initializing client: account hunter2@example.com is locked",
            QStringLiteral("1Password is locked"), again },
        { QStringLiteral("1password"), "[ERROR] 2026/12/22 19:52:56 authorization prompt dismissed, please try again",
            QStringLiteral("didn't get your OK"), QStringLiteral("approve") },
        { QStringLiteral("1password"),
            "[ERROR] 2026/12/22 19:52:56 connecting to desktop app timed out, make sure it is installed, running and CLI integration is enabled",
            QStringLiteral("took too long"), again },
        { QStringLiteral("1password"), "No accounts configured for use with 1Password CLI.", QStringLiteral("isn't connected yet"), again },
        { QStringLiteral("1password"), "[ERROR] 2026/12/22 19:52:56 request blocked", QStringLiteral("couldn't get your logins"), again },
        { QStringLiteral("1password"), "[ERROR] something new about hunter2@example.com", QStringLiteral("couldn't get your logins"), again },
        { QStringLiteral("bitwarden"), "rbw list: failed to unlock database: failed to read password from pinentry", QStringLiteral("Bitwarden is locked"), again },
        { QStringLiteral("bitwarden"), "rbw list: configuration email not set (hunter2@example.com)", QStringLiteral("isn't signed in"), again },
        { QStringLiteral("bitwarden"), "thread panicked at hunter2", QStringLiteral("couldn't get your logins"), again },
        { QStringLiteral("keepassxc"), "Error while reading the database: Invalid credentials were provided (hunter2)", QStringLiteral("KeePassXC couldn't open"), again },
        { QStringLiteral("pass"), "gpg: decryption failed: No secret key hunter2", QStringLiteral("pass couldn't unlock"), again },
    };

    qputenv("PASSWORD_STORE_DIR", QFile::encodeName(tmp.path()));
    QFile passItem(tmp.filePath(QStringLiteral("item-1.gpg")));
    expect(passItem.open(QIODevice::WriteOnly), QStringLiteral("regular pass fixture"));
    passItem.close();
    qputenv("KEEPASSXC_DB", QFile::encodeName(tmp.path()));
    QtMessageHandler const previous = qInstallMessageHandler([](QtMsgType, QMessageLogContext const&, QString const& text) {
        QMutexLocker const lock(&g_logMutex);
        g_log += text + QLatin1Char('\n');
    });
    QString const tool = tmp.filePath(QStringLiteral("tool"));
    for (Case const& c : cases) {
        QFile text(tmp.filePath(QStringLiteral("text")));
        if (text.open(QIODevice::WriteOnly | QIODevice::Truncate))
            text.write(c.toolText);
        text.close();
        writeExecutable(tool, "#!/bin/sh\ncat '" + QFile::encodeName(text.fileName()) + "' >&2\nexit 1\n");

        QString err;
        Ravel::CredentialSecret secret;
        expect(!CredentialBackends::fetchSecretForBackend(c.provider, tool, QStringLiteral("item-1"), false, {}, secret, err),
            QStringLiteral("a failing tool gives no login"));
        QString const what = QStringLiteral("%1 '%2' -> '%3'").arg(c.provider, QString::fromUtf8(c.toolText).left(60), err);
        expect(err.contains(c.says) && err.contains(c.nextStep, Qt::CaseInsensitive), QStringLiteral("says what happened and what to do: %1").arg(what));
        expect(!err.contains(QStringLiteral("ERROR")) && !err.contains(QStringLiteral("hunter2")) && !err.contains(QStringLiteral("2026/")),
            QStringLiteral("never the tool's own text: %1").arg(what));
        expect(err.endsWith(QLatin1Char('.')) && err.size() <= 200, QStringLiteral("whole, and short: %1").arg(what));
        if (c.provider != QStringLiteral("pass")) {
            QVector<Ravel::CredentialEntry> entries;
            QString listErr;
            expect(!CredentialBackends::listEntriesForBackend(c.provider, tool, entries, listErr) && listErr == err,
                QStringLiteral("the list of logins fails with the same message: %1 / '%2'").arg(what, listErr));
        }
    }

    // Not installed any more, and one that never answers.
    QString err;
    QVector<Ravel::CredentialEntry> entries;
    expect(!CredentialBackends::listEntriesForBackend(QStringLiteral("1password"), tmp.filePath(QStringLiteral("gone")), entries, err)
            && err.contains(QStringLiteral("isn't installed")) && err.contains(again),
        QStringLiteral("a missing op says it isn't installed (got '%1')").arg(err));
    writeExecutable(tool, "#!/bin/sh\nexec sleep 5\n");
    QByteArray out;
    auto problem = CredentialBackends::ToolProblem::None;
    expect(!CredentialBackends::runSubprocess(tool, {}, out, err, 200, 1024, &problem) && problem == CredentialBackends::ToolProblem::TimedOut,
        QStringLiteral("a tool that never answers timed out"));

    qInstallMessageHandler(previous);
    qunsetenv("KEEPASSXC_DB");
    qunsetenv("PASSWORD_STORE_DIR");
    QMutexLocker const lock(&g_logMutex);
    expect(g_log.contains(QStringLiteral("1password: refused")) && !g_log.contains(QStringLiteral("hunter2")) && !g_log.contains(QStringLiteral("connecting to")),
        QStringLiteral("the log says what kind of problem it was, never the tool's own text (got '%1')").arg(g_log));
}

void testPrefersOpSetUpForTheApp()
{
    using Ravel::CredentialBackends;
    QTemporaryDir plain;
    QTemporaryDir setUp;
    QTemporaryDir plainToo;
    for (QTemporaryDir const* dir : { &plain, &setUp, &plainToo })
        writeExecutable(dir->filePath(QStringLiteral("op")), "#!/bin/sh\nexit 0\n");
    QStringList const dirs { plain.path(), setUp.path(), plainToo.path() };
    expect(CredentialBackends::findOnePasswordTool(dirs) == plain.filePath(QStringLiteral("op")),
        QStringLiteral("with only plain copies of op, the first in PATH is used"));

    QByteArray const path = QFile::encodeName(setUp.filePath(QStringLiteral("op")));
    struct stat info {};
    if (::chmod(path.constData(), 02755) != 0 || ::stat(path.constData(), &info) != 0 || !(info.st_mode & S_ISGID)) {
        std::cout << "SKIP: this file system doesn't keep the set-group-ID bit\n";
        return;
    }
    expect(CredentialBackends::findOnePasswordTool(dirs) == plain.filePath(QStringLiteral("op")) || ::getuid() == 0,
        QStringLiteral("a set-group-ID op that root didn't install doesn't"));
    expect(CredentialBackends::findOnePasswordTool(dirs, ::getuid()) == setUp.filePath(QStringLiteral("op")),
        QStringLiteral("the op set up for 1Password's app wins over a plain one earlier in PATH"));
    expect(CredentialBackends::findOnePasswordTool({}).isEmpty(), QStringLiteral("no op, no path"));
}

void testTryAgainReallyTriesAgain()
{
    auto* cfg = Ravel::RavelConfig::instance();
    cfg->setCredentialsEnabled(true);
    cfg->setCredentialsProvider(QStringLiteral("auto"));

    QTemporaryDir bin;
    Ravel::CredentialManager mgr(false);
    mgr.setSecretServiceAvailableForTesting(false);
    mgr.setSearchPathsForTesting({ bin.path() });
    int answers = 0;
    qsizetype logins = 0;
    QString status;
    QObject::connect(&mgr, &Ravel::CredentialManager::originQueryReady,
        [&](int, QString const&, QVariantList const& entries, QString const& message) {
            ++answers;
            logins = entries.size();
            status = message;
        });
    auto const ask = [&](bool again) {
        answers = 0;
        if (again)
            mgr.retryForOrigin(QStringLiteral("https://x.com/login"), 5);
        else
            mgr.queryForOrigin(QStringLiteral("https://x.com/login"), 5);
        waitUntil([&]() { return answers > 0 && !mgr.indexing(); }, 8000);
        return answers;
    };

    waitUntil([&]() { return !mgr.availableProviders().isEmpty(); });
    ask(false);
    expect(logins == 0 && status.contains(QStringLiteral("can't find a password manager")), QStringLiteral("nothing installed yet (got '%1')").arg(status));

    // Installed since, but its app says no. The stand-in counts how often it is really asked.
    QString const count = bin.filePath(QStringLiteral("count"));
    QByteArray const counting = "#!/bin/sh\necho x >> '" + QFile::encodeName(count) + "'\n";
    QString const op = bin.filePath(QStringLiteral("op"));
    writeExecutable(op, counting + "echo \"" + kOpRefused + "\" >&2\nexit 1\n");
    expect(ask(true) == 1 && status.contains(QStringLiteral("turned Ravel away")) && readAll(count) == "x",
        QStringLiteral("Try again finds a password manager installed since (got '%1')").arg(status));
    expect(ask(false) == 1 && readAll(count) == "x", QStringLiteral("a page asking again at once doesn't bother 1Password"));
    expect(ask(true) == 1 && readAll(count) == "x\nx", QStringLiteral("Try again at once really asks 1Password again"));

    writeExecutable(op, counting + "printf '[{\"id\":\"op-1\",\"title\":\"X\",\"urls\":[{\"href\":\"https://x.com\"}]}]'\n");
    expect(ask(true) == 1 && logins == 1 && status.isEmpty() && readAll(count) == "x\nx\nx",
        QStringLiteral("Try again shows the logins once 1Password answers (got %1, '%2')").arg(logins).arg(status));
}

}

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QCoreApplication app(argc, argv);
    if (qEnvironmentVariableIsSet("RAVEL_TEST_PRETEND_RAVEL"))
        return runPretendRavel(qEnvironmentVariable("RAVEL_TEST_DIR"), qEnvironmentVariableIntValue("RAVEL_TEST_PRETEND_RAVEL"));
    if (QStringList const args = app.arguments(); args.size() == 3 && args.at(1) == QStringLiteral("--pretend-desktop"))
        return runPretendDesktop(args.at(2));
    else if (args.size() == 3 && args.at(1) == QStringLiteral("--pretend-shell"))
        return runPretendShell(args.at(2));
    else if (args.size() == 4 && args.at(1) == QStringLiteral("--left-behind"))
        return runLeftBehindRavel(args.at(2), args.at(3), false);
    if (qEnvironmentVariableIsSet("RAVEL_TEST_RESTARTED")) // a restart passes no arguments
        return runLeftBehindRavel(qEnvironmentVariable("RAVEL_TEST_DIR"), qEnvironmentVariable("RAVEL_TEST_LEFT_BEHIND"), true);
    app.setApplicationName(QStringLiteral("ravel-credentials-tests"));

    testOriginAndTransportBoundaries();
    testFailClosedHostMatching();
    testMemoryWipe();
    testTotpSanitizationAndBackendParsers();
    testSubprocessSecurityHardening();
    testSubprocessGetsHostEnvironment();
    testSecretServiceMetadataOnlyIndexingAndSingleFetch();
    testProviderChangeDuringIndex();
    testCredentialWorkerExceptions();
    testCredentialManagerDetectionAndSecurityFlow();
    testFramesAndSites();
    testCredentialsConfigRoundTripAndReset();
    testIndexFailureRecoveryAndLargeVaultCaps();
    testOnePasswordAfterRavelRestartsItself();
    testRestartWhenTheTerminalGoesOnWithoutRavel();
    testPlainMessagesNeverRawToolText();
    testPrefersOpSetUpForTheApp();
    testTryAgainReallyTriesAgain();

    if (g_failures > 0) {
        std::cerr << g_failures << " credentials test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all credentials matcher, backend parser, Secret Service, and security tests passed\n";
    return 0;
}
