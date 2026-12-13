#include "config/RavelConfig.h"
#include "credentials/CredentialBackends.h"
#include "credentials/CredentialManager.h"
#include "credentials/CredentialMatcher.h"
#include "credentials/CredentialTypes.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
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

    QString providerId() const override { return id; }
    QString providerName() const override { return name; }

    bool listEntries(QVector<Ravel::CredentialEntry>& out, QString& errorOut) override
    {
        Q_UNUSED(errorOut);
        ++listCalls;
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

void testOriginAndTransportBoundaries()
{
    using Ravel::CredentialMatcher;

    // Allowed origins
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

    // Strictly refused origins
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
             QStringLiteral("ftp://example.com/"),
             QStringLiteral("https://evil.com@github.com/login"),
             QStringLiteral(""),
         }) {
        expect(!CredentialMatcher::isOriginEligible(refused),
            QStringLiteral("origin strictly refused: ") + refused);
    }

    // Navigation race exact origin equality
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

void testStrictHostAndEtldMatching()
{
    using Ravel::CredentialMatcher;

    // Valid domain & subdomain matches
    expect(CredentialMatcher::hostsMatch(QStringLiteral("github.com"), QStringLiteral("github.com")),
        QStringLiteral("exact domain match"));
    expect(CredentialMatcher::hostsMatch(QStringLiteral("app.github.com"), QStringLiteral("github.com")),
        QStringLiteral("subdomain matches apex"));
    expect(CredentialMatcher::hostsMatch(QStringLiteral("github.com"), QStringLiteral("login.github.com")),
        QStringLiteral("apex matches subdomain"));
    expect(CredentialMatcher::hostsMatch(QStringLiteral("login.example.co.uk"), QStringLiteral("example.co.uk")),
        QStringLiteral("multi-part ccTLD eTLD+1 matches"));

    // Attack / boundary rejections
    expect(!CredentialMatcher::hostsMatch(QStringLiteral("evil-github.com"), QStringLiteral("github.com")),
        QStringLiteral("reject evil-github.com vs github.com"));
    expect(!CredentialMatcher::hostsMatch(QStringLiteral("github.com.evil.org"), QStringLiteral("github.com")),
        QStringLiteral("reject github.com.evil.org vs github.com"));
    expect(!CredentialMatcher::hostsMatch(QStringLiteral("example.co.uk"), QStringLiteral("co.uk")),
        QStringLiteral("reject bare public suffix co.uk"));
    expect(!CredentialMatcher::hostsMatch(QStringLiteral("github.com"), QStringLiteral("com")),
        QStringLiteral("reject bare TLD com"));
    expect(!CredentialMatcher::hostsMatch(QStringLiteral("alice.github.io"), QStringLiteral("bob.github.io")),
        QStringLiteral("reject cross-tenant github.io sites"));
    expect(!CredentialMatcher::hostsMatch(QStringLiteral("alice.github.io"), QStringLiteral("github.io")),
        QStringLiteral("reject bare github.io suffix"));
    expect(!CredentialMatcher::hostsMatch(QStringLiteral("127.0.0.1"), QStringLiteral("example.com")),
        QStringLiteral("reject IP vs domain"));
    expect(!CredentialMatcher::hostsMatch(QStringLiteral("127.0.0.1"), QStringLiteral("127.0.0.2")),
        QStringLiteral("reject different IPs"));
    expect(!CredentialMatcher::hostsMatch(QStringLiteral("localhost.evil.com"), QStringLiteral("localhost")),
        QStringLiteral("reject localhost.evil.com vs localhost"));
    expect(!CredentialMatcher::hostsMatch(QStringLiteral("github.com"), QStringLiteral("*.github.com")),
        QStringLiteral("reject wildcard host entry"));

    // Exact host ranked before subdomain match
    Ravel::CredentialEntry subEntry;
    subEntry.itemId = QStringLiteral("sub");
    subEntry.title = QStringLiteral("AAA Subdomain");
    subEntry.hosts = { QStringLiteral("auth.github.com") };
    Ravel::CredentialEntry exactEntry;
    exactEntry.itemId = QStringLiteral("exact");
    exactEntry.title = QStringLiteral("ZZZ Exact");
    exactEntry.hosts = { QStringLiteral("github.com") };
    auto const ghOrigin = CredentialMatcher::parseEligibleOrigin(QStringLiteral("https://github.com/login"));
    auto const filtered = CredentialMatcher::filterEntriesForOrigin({ subEntry, exactEntry }, ghOrigin);
    expect(filtered.size() == 2 && filtered.at(0).itemId == QStringLiteral("exact"),
        QStringLiteral("exact host match is ranked before sibling subdomain match"));

    // Item ID sanitization (leading dash & control chars rejected)
    expect(CredentialMatcher::isValidItemId(QStringLiteral("abc123_def/login")), QStringLiteral("normal itemId accepted"));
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

void testBackendParsers()
{
    using Ravel::CredentialBackends;

    // 1. 1Password list & item JSON
    {
        QByteArray const listJson = R"([
            {
                "id": "op-item-1",
                "title": "GitHub",
                "additional_information": "alice@example.com",
                "urls": [{"primary": true, "href": "https://github.com/login"}],
                "tags": ["2fa"]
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
        expect(entries.size() == 1
                && entries.at(0).itemId == QStringLiteral("op-item-1")
                && entries.at(0).username == QStringLiteral("alice@example.com")
                && entries.at(0).hosts == QStringList({ QStringLiteral("github.com") })
                && entries.at(0).hasTotp,
            QStringLiteral("1Password parser extracts metadata and skips leading-dash IDs"));

        QByteArray const itemJson = R"({
            "id": "op-item-1",
            "fields": [
                {"id": "username", "purpose": "USERNAME", "value": "alice@example.com"},
                {"id": "password", "purpose": "PASSWORD", "value": "P@ss\"'\\$;123"},
                {"id": "otp", "type": "OTP", "totp": "654 321"}
            ]
        })";
        Ravel::CredentialSecret secret;
        expect(CredentialBackends::parseOnePasswordItemJson(itemJson, secret),
            QStringLiteral("parseOnePasswordItemJson succeeds"));
        expect(secret.username == QStringLiteral("alice@example.com")
                && secret.password == QStringLiteral("P@ss\"'\\$;123")
                && secret.totp == QStringLiteral("654321"),
            QStringLiteral("1Password item parser extracts exact password & clean TOTP"));
    }

    // 2. Bitwarden (rbw) JSON + tab-separated + get JSON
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

        QByteArray const rbwGet = R"({"data":{"username":"dev@example.org","password":"bw-secret-value","totp":"otpauth://totp/..."}})";
        Ravel::CredentialSecret secret;
        expect(CredentialBackends::parseBitwardenGetOutput(rbwGet, secret)
                && secret.username == QStringLiteral("dev@example.org")
                && secret.password == QStringLiteral("bw-secret-value")
                && secret.totp.isEmpty(),
            QStringLiteral("Bitwarden rbw get JSON parser extracts login and does not treat otpauth URI as code"));
    }

    // 3. Linux Secret Service (secret-tool search output)
    {
        QByteArray const stOut =
            "[/org/freedesktop/secrets/collection/login/1]\n"
            "label = GitHub Login\n"
            "secret = NEVER_KEEP_THIS_IN_INDEX\n"
            "attribute.xdg:schema = org.freedesktop.Secret.Generic\n"
            "attribute.domain = github.com\n"
            "attribute.username = erik\n";
        QVector<Ravel::CredentialEntry> entries;
        expect(CredentialBackends::parseSecretToolSearchOutput(stOut, entries) && entries.size() == 1,
            QStringLiteral("secret-tool search parser produces 1 metadata entry"));
        expect(!entries.at(0).itemId.contains(QStringLiteral("NEVER_KEEP_THIS_IN_INDEX"))
                && !entries.at(0).title.contains(QStringLiteral("NEVER_KEEP_THIS_IN_INDEX"))
                && entries.at(0).username == QStringLiteral("erik")
                && entries.at(0).hosts == QStringList({ QStringLiteral("github.com") }),
            QStringLiteral("secret-tool metadata entry never retains secret value"));

        QStringList lookupArgs;
        expect(CredentialBackends::parseSecretToolLookupItemId(entries.at(0).itemId, lookupArgs)
                && lookupArgs == QStringList({ QStringLiteral("domain"), QStringLiteral("github.com"), QStringLiteral("username"), QStringLiteral("erik") }),
            QStringLiteral("secret-tool lookup itemId round-trips safely"));
        expect(!CredentialBackends::parseSecretToolLookupItemId(QStringLiteral("st:-bad=val"), lookupArgs),
            QStringLiteral("secret-tool lookup rejects leading-dash attribute keys"));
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
        expect(CredentialBackends::parseKeepassxcShowOutput(kpShow, kpSecret)
                && kpSecret.username == QStringLiteral("alice@work.org")
                && kpSecret.password == QStringLiteral(" leading-space-pw")
                && kpSecret.totp == QStringLiteral("112233"),
            QStringLiteral("KeePassXC show parser preserves password & TOTP"));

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

    // Timeout enforcement
    QString const sleepScript = tmp.filePath(QStringLiteral("slow-cmd"));
    writeExecutable(sleepScript, "#!/bin/sh\nsleep 5\n");
    expect(!CredentialBackends::runSubprocess(sleepScript, {}, out, err, 200),
        QStringLiteral("slow subprocess is killed cleanly on timeout"));
    expect(out.isEmpty() && err.contains(QStringLiteral("timed out")),
        QStringLiteral("timed out subprocess wipes stdout and reports timeout"));

    // 1 MiB stdout cap enforcement (tested with small cap for speed)
    QString const bigScript = tmp.filePath(QStringLiteral("big-cmd"));
    writeExecutable(bigScript, "#!/bin/sh\nhead -c 65536 /dev/zero | tr '\\0' 'A'\n");
    expect(!CredentialBackends::runSubprocess(bigScript, {}, out, err, 2000, 1024),
        QStringLiteral("oversized subprocess output is rejected cleanly"));
    expect(out.isEmpty(), QStringLiteral("oversized subprocess wipes partial stdout"));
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
    cfg->setCredentialsProvider(QStringLiteral("auto"));
    cfg->flushPendingWrites();

    // 1. Provider auto-detection priority: 1password > bitwarden > keepassxc > secret-service > pass
    {
        QTemporaryDir fakeBin;
        writeExecutable(fakeBin.filePath(QStringLiteral("pass")), "#!/bin/sh\nexit 0\n");
        writeExecutable(fakeBin.filePath(QStringLiteral("secret-tool")), "#!/bin/sh\nexit 0\n");

        Ravel::CredentialManager mgr(nullptr, false);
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
    }

    // 2. Injectable test backend: indexing, TTL caching, on-demand secret fetch,
    //    navigation-race abort, leading-dash itemId guard, HTTP refusal, and zero disk secrets!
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
        mock->entries = { ghEntry };
        QString const secretPw = QStringLiteral("TopSecret_NEVER_ON_DISK_\"'\\$;");
        QString const secretTotp = QStringLiteral("987654");
        mock->usernames.insert(QStringLiteral("gh-1"), QStringLiteral("alice@example.com"));
        mock->passwords.insert(QStringLiteral("gh-1"), secretPw);
        mock->totps.insert(QStringLiteral("gh-1"), secretTotp);

        Ravel::CredentialManager mgr(nullptr, false);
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

        // On-demand fill succeeds on matching origin and delivers exact secret
        QString currentTabUrl = QStringLiteral("https://github.com/login");
        QString filledPw;
        QString filledTotp;
        mgr.setFillTabCallback([&](int, QString const& expectedOrigin, Ravel::CredentialSecret const& s, bool totpOnly, QString& detail) {
            if (!Ravel::CredentialMatcher::originsMatchExactly(currentTabUrl, expectedOrigin)) {
                detail = QStringLiteral("Origin navigated away");
                return Ravel::CredentialManager::FillOutcome::AbortedOriginMismatch;
            }
            if (totpOnly)
                filledTotp = s.totp;
            else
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
        mgr.fillCredential(12, QStringLiteral("https://github.com"), QStringLiteral("1password"), QStringLiteral("gh-1"), false);
        expect(waitUntil([&]() { return succeeded; }), QStringLiteral("explicit fillCredential succeeds"));
        expect(filledPw == secretPw && succeededHost == QStringLiteral("github.com") && mock->fetchCalls.load() == 1,
            QStringLiteral("exact password delivered to C++ callback and non-sensitive host emitted"));

        // Navigation-race abort: tab navigates to attacker origin before fill
        currentTabUrl = QStringLiteral("https://evil.example.com/phish");
        filledPw.clear();
        bool aborted = false;
        QObject::connect(&mgr, &Ravel::CredentialManager::autofillAborted,
            [&](int, QString const&) { aborted = true; });
        mgr.fillCredential(12, QStringLiteral("https://github.com"), QStringLiteral("1password"), QStringLiteral("gh-1"), false);
        expect(waitUntil([&]() { return aborted; }), QStringLiteral("navigation-race origin change aborts fill"));
        expect(filledPw.isEmpty(), QStringLiteral("aborted fill never delivers secret"));

        // Leading-dash itemId rejected before calling backend
        int const callsBefore = mock->fetchCalls.load();
        bool failedBadId = false;
        QObject::connect(&mgr, &Ravel::CredentialManager::autofillFailed,
            [&](int, QString const&) { failedBadId = true; });
        mgr.fillCredential(12, QStringLiteral("https://github.com"), QStringLiteral("1password"), QStringLiteral("--evil-flag"), false);
        expect(failedBadId && mock->fetchCalls.load() == callsBefore,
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

}

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-credentials-tests"));

    testOriginAndTransportBoundaries();
    testStrictHostAndEtldMatching();
    testMemoryWipe();
    testBackendParsers();
    testSubprocessSecurityHardening();
    testCredentialManagerDetectionAndSecurityFlow();
    testCredentialsConfigRoundTripAndReset();

    if (g_failures > 0) {
        std::cerr << g_failures << " credentials test(s) failed\n";
        return 1;
    }
    std::cout << "OK: all credentials matcher, backend parser, and security tests passed\n";
    return 0;
}
