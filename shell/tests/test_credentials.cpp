#include "config/HostEnvironment.h"
#include "config/RavelConfig.h"
#include "credentials/CredentialBackends.h"
#include "credentials/CredentialManager.h"
#include "credentials/CredentialMatcher.h"
#include "credentials/CredentialTypes.h"
#include "credentials/SecretServiceClient.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <iostream>
#include <sys/stat.h>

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

    bool isServiceRegistered() override { return registered; }

    bool searchAllItemMetadata(QVector<Ravel::SecretServiceItemMeta>& out, QString& errorOut) override
    {
        Q_UNUSED(errorOut);
        ++searchCalls;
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
    expect(!CredentialMatcher::originsMatchExactly(
               QStringLiteral("http://example.com/a"),
               QStringLiteral("http://example.com/b")),
        QStringLiteral("ineligible http internet origins never match"));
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
                "additional_information": "erik@obsidian.md",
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
    char const* const glVariables[] = { "__EGL_VENDOR_LIBRARY_DIRS", "LIBGL_DRIVERS_PATH", "GBM_BACKENDS_PATH",
        "LIBVA_DRIVERS_PATH", "VK_DRIVER_FILES", "VK_ICD_FILENAMES", "VK_LOADER_LAYERS_DISABLE" };
    bool const hadXdg = qEnvironmentVariableIsSet("XDG_DATA_DIRS");
    QByteArray const oldXdg = qgetenv("XDG_DATA_DIRS");
    qputenv("XDG_DATA_DIRS", "/usr/share/user-own");
    for (char const* name : glVariables) {
        qunsetenv(name);
        HostEnvironment::setForRavelOnly(name, QByteArray("/nix/store/fake-mesa/") + name);
    }
    HostEnvironment::setForRavelOnly("XDG_DATA_DIRS", "/usr/share/user-own:/nix/store/fake-mesa/share");

    QByteArray out;
    QString err;
    expect(CredentialBackends::runSubprocess(envScript, {}, out, err), QStringLiteral("env-dump runs as a password manager CLI"));
    QMap<QByteArray, QByteArray> env;
    for (QByteArray const& line : out.split('\0')) {
        qsizetype const eq = line.indexOf('=');
        if (eq > 0)
            env.insert(line.left(eq), line.mid(eq + 1));
    }
    for (char const* name : glVariables)
        expect(!env.contains(name), QStringLiteral("password manager CLI does not get %1").arg(QLatin1String(name)));
    expect(env.value("XDG_DATA_DIRS") == "/usr/share/user-own",
        QStringLiteral("password manager CLI gets the user's own XDG_DATA_DIRS (got %1)").arg(QString::fromLocal8Bit(env.value("XDG_DATA_DIRS"))));
    expect(env.contains("PATH"), QStringLiteral("password manager CLI still gets the rest of the environment"));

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
    mgr.setFillTabCallback([&](int, QString const&, Ravel::CredentialSecret const& s, bool, QString const&, QString&) {
        filledUser = s.username;
        filledPw = s.password;
        return Ravel::CredentialManager::FillOutcome::Succeeded;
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
        mgr.setFillTabCallback([&](int, QString const& expectedOrigin, Ravel::CredentialSecret const& s, bool totpOnly, QString const& fieldKind, QString& detail) {
            if (!Ravel::CredentialMatcher::originsMatchExactly(currentTabUrl, expectedOrigin)) {
                detail = QStringLiteral("Origin navigated away");
                return Ravel::CredentialManager::FillOutcome::AbortedOriginMismatch;
            }
            receivedFieldKind = fieldKind;
            filledTotp = s.totp;
            if (!totpOnly)
                filledPw = s.password;
            return Ravel::CredentialManager::FillOutcome::Succeeded;
        });

        bool succeeded = false;
        QString succeededHost;
        QObject::connect(&mgr, &Ravel::CredentialManager::autofillSucceeded,
            [&](int, QString const& host, bool) {
                succeeded = true;
                succeededHost = host;
            });
        mgr.fillCredential(12, QStringLiteral("https://github.com"), QStringLiteral("1password"), QStringLiteral("gh-1"), false, QStringLiteral("password"));
        expect(waitUntil([&]() { return succeeded; }), QStringLiteral("explicit fillCredential succeeds"));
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
        obsEntry.username = QStringLiteral("erik@obsidian.md");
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

}

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-credentials-tests"));

    testOriginAndTransportBoundaries();
    testFailClosedHostMatching();
    testMemoryWipe();
    testTotpSanitizationAndBackendParsers();
    testSubprocessSecurityHardening();
    testSubprocessGetsHostEnvironment();
    testSecretServiceMetadataOnlyIndexingAndSingleFetch();
    testCredentialManagerDetectionAndSecurityFlow();
    testCredentialsConfigRoundTripAndReset();
    testIndexFailureRecoveryAndLargeVaultCaps();

    if (g_failures > 0) {
        std::cerr << g_failures << " credentials test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all credentials matcher, backend parser, Secret Service, and security tests passed\n";
    return 0;
}
