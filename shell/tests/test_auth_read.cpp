#include "automation/AuthReadPolicy.h"
#include "automation/AutomationServer.h"
#include "config/ConfigTomlEditor.h"
#include "config/RavelConfig.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <atomic>
#include <iostream>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

using Ravel::AuthReadPolicy;
using Ravel::AutomationServer;
using Ravel::PageAttentionKind;
using Ravel::PolicyDecision;
using Ravel::RavelConfig;

namespace {

int g_failures = 0;

void expect(bool cond, QString const& msg)
{
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << "\n";
        ++g_failures;
    }
}

mode_t fileMode(QString const& path)
{
    struct stat st {};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0)
        return 0;
    return st.st_mode & 07777;
}

void testConfigParsingSavingAndParity()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    QString const cfgPath = tmp.filePath(QStringLiteral("ravel/config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("ravel/theme.toml"));

    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);

    // Defaults must keep automation strictly OFF.
    expect(!cfg.automationEnabled(), QStringLiteral("automation.enabled defaults to false"));
    expect(cfg.automationDefaultTrust() == QStringLiteral("off"), QStringLiteral("automation.default_trust defaults to off"));
    expect(cfg.spaceAutomationTrust(QStringLiteral("default")) == QStringLiteral("off"), QStringLiteral("space inherits default trust off"));
    expect(!cfg.spaceAutomationAllowAuth(QStringLiteral("default")), QStringLiteral("space allow_agent_auth defaults false"));
    expect(cfg.spaceAutomationAllowedDomains(QStringLiteral("default")).isEmpty(), QStringLiteral("space allowed_domains defaults empty"));

    // Mutate per-Space policy & flush atomically.
    cfg.setAutomationEnabled(true);
    cfg.setSpaceAutomationTrust(QStringLiteral("automation"), QStringLiteral("read-only"));
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("automation"), true);
    expect(cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("Netflix.COM")),
        QStringLiteral("addSpaceAutomationDomain normalizes case"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("netflix.com")),
        QStringLiteral("duplicate domain ignored"));
    expect(cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("youtube.com")),
        QStringLiteral("add youtube.com"));
    expect(cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("localhost")),
        QStringLiteral("allow explicit localhost"));
    expect(cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("127.0.0.1")),
        QStringLiteral("allow explicit 127.0.0.1"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("*.netflix.com")),
        QStringLiteral("reject wildcard domain"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("com")),
        QStringLiteral("reject bare TLD"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("co.uk")),
        QStringLiteral("reject bare public suffix"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("https://netflix.com")),
        QStringLiteral("reject scheme in domain"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("netflix.com:443")),
        QStringLiteral("reject port in domain"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("user@netflix.com")),
        QStringLiteral("reject userinfo in domain"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("")),
        QStringLiteral("reject empty domain"));

    cfg.flushPendingWrites();

    // Reload from disk and verify round-trip.
    RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    expect(reloaded.lastConfigValid(), QStringLiteral("reloaded automation config valid"));
    expect(reloaded.automationEnabled(), QStringLiteral("reloaded automation.enabled true"));
    expect(reloaded.spaceAutomationTrust(QStringLiteral("automation")) == QStringLiteral("read-only"),
        QStringLiteral("reloaded space trust read-only"));
    expect(reloaded.spaceAutomationEffectiveAuthAllowed(QStringLiteral("automation")),
        QStringLiteral("effective auth allowed when global+space enabled"));
    expect(reloaded.spaceAutomationAllowedDomains(QStringLiteral("automation"))
            == QStringList { QStringLiteral("netflix.com"), QStringLiteral("youtube.com"), QStringLiteral("localhost"), QStringLiteral("127.0.0.1") },
        QStringLiteral("reloaded allowed_domains exact"));

    // Strict ID lookup (S6): renaming another Space ("space-99") to "Automation" must NOT inherit "automation" policy!
    expect(reloaded.spaceAutomationTrust(QStringLiteral("space-99"), QStringLiteral("Automation")) == QStringLiteral("off"),
        QStringLiteral("strict ID lookup does not inherit policy from another Space display name"));

    // Remove domain works cleanly.
    expect(cfg.removeSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("localhost")),
        QStringLiteral("remove localhost"));
    expect(!cfg.spaceAutomationAllowedDomains(QStringLiteral("automation")).contains(QStringLiteral("localhost")),
        QStringLiteral("localhost removed"));

    // Strict rejection of malformed TOML configs.
    RavelConfig strict(false);
    expect(!strict.loadFromTomlStrings(QStringLiteral("[automation.spaces.Auto]\ntrust = \"read-only\"\n")),
        QStringLiteral("reject uppercase space key"));
    expect(!strict.loadFromTomlStrings(QStringLiteral("[automation.spaces.auto]\ntrust = \"admin\"\n")),
        QStringLiteral("reject unknown trust tier"));
    expect(!strict.loadFromTomlStrings(QStringLiteral("[automation.spaces.auto]\nunknown_key = true\n")),
        QStringLiteral("reject unknown field in space table"));
    expect(!strict.loadFromTomlStrings(QStringLiteral("[automation.spaces.auto]\nallowed_domains = [\"*.netflix.com\"]\n")),
        QStringLiteral("reject wildcard domain in TOML"));
    expect(!strict.loadFromTomlStrings(QStringLiteral("[automation.spaces.auto]\nallowed_domains = [\"com\"]\n")),
        QStringLiteral("reject bare TLD in TOML"));

    // Reset automation category clears global & per-Space settings.
    cfg.resetCategory(QStringLiteral("automation"));
    expect(!cfg.automationEnabled(), QStringLiteral("resetCategory restores automation.enabled=false"));
    expect(cfg.spaceAutomationTrust(QStringLiteral("automation")) == QStringLiteral("off"),
        QStringLiteral("resetCategory restores space trust off"));
    expect(cfg.spaceAutomationAllowedDomains(QStringLiteral("automation")).isEmpty(),
        QStringLiteral("resetCategory clears allowed_domains"));
}

void testDomainAllowlistAndUrlValidation()
{
    QStringList const allow = {
        QStringLiteral("netflix.com"),
        QStringLiteral("youtube.com"),
        QStringLiteral("localhost"),
        QStringLiteral("127.0.0.1"),
    };

    expect(!AuthReadPolicy::hostMatchesAllowlist(QStringLiteral("netflix.com"), {}),
        QStringLiteral("empty allowlist fails closed"));
    expect(AuthReadPolicy::hostMatchesAllowlist(QStringLiteral("netflix.com"), allow),
        QStringLiteral("exact host match"));
    expect(AuthReadPolicy::hostMatchesAllowlist(QStringLiteral("www.netflix.com"), allow),
        QStringLiteral("subdomain match"));
    expect(AuthReadPolicy::hostMatchesAllowlist(QStringLiteral("a.b.youtube.com"), allow),
        QStringLiteral("multi-level subdomain match"));
    expect(AuthReadPolicy::hostMatchesAllowlist(QStringLiteral("NETFLIX.COM."), allow),
        QStringLiteral("case-insensitive trailing-dot FQDN match"));
    expect(!AuthReadPolicy::hostMatchesAllowlist(QStringLiteral("evilnetflix.com"), allow),
        QStringLiteral("reject suffix without label boundary"));
    expect(!AuthReadPolicy::hostMatchesAllowlist(QStringLiteral("not-netflix.com"), allow),
        QStringLiteral("reject hyphenated lookalike"));
    expect(AuthReadPolicy::hostMatchesAllowlist(QStringLiteral("localhost"), allow),
        QStringLiteral("exact localhost allowed when listed"));
    expect(!AuthReadPolicy::hostMatchesAllowlist(QStringLiteral("evil.localhost"), allow),
        QStringLiteral("subdomain of localhost rejected"));
    expect(AuthReadPolicy::hostMatchesAllowlist(QStringLiteral("127.0.0.1"), allow),
        QStringLiteral("exact 127.0.0.1 allowed when listed"));
    expect(!AuthReadPolicy::hostMatchesAllowlist(QStringLiteral("evil.127.0.0.1"), allow),
        QStringLiteral("subdomain of 127.0.0.1 rejected"));

    QString norm, host;
    expect(AuthReadPolicy::validateAuthHttpUrl(QStringLiteral("https://www.netflix.com/browse?id=1"), norm, host)
            && host == QStringLiteral("www.netflix.com"),
        QStringLiteral("valid https URL accepted"));
    expect(AuthReadPolicy::validateAuthHttpUrl(QStringLiteral("http://127.0.0.1:8080/dashboard"), norm, host)
            && host == QStringLiteral("127.0.0.1"),
        QStringLiteral("valid local http URL with port accepted"));

    for (QString const& bad : QStringList {
             QStringLiteral("http://example.com/private"),
             QStringLiteral("http://www.netflix.com/browse"),
             QStringLiteral("file:///etc/passwd"),
             QStringLiteral("data:text/html,<h1>hi</h1>"),
             QStringLiteral("javascript:alert(1)"),
             QStringLiteral("about:blank"),
             QStringLiteral("ravel://settings"),
             QStringLiteral("ftp://netflix.com/file"),
             QStringLiteral("https://user:pass@netflix.com/browse"),
             QStringLiteral("https://netflix.com@evil.com/browse"),
             QStringLiteral("https://netflix.com/has space"),
             QStringLiteral("https://netflix.com/\ninjected"),
             QStringLiteral(""),
         }) {
        expect(!AuthReadPolicy::validateAuthHttpUrl(bad, norm, host),
            QStringLiteral("reject invalid auth URL '%1'").arg(bad));
    }

    // S2: Reject bare multi-label & hosting public suffixes, accept subdomains under them
    for (QString const& badSuffix : QStringList {
             QStringLiteral("github.io"),
             QStringLiteral("herokuapp.com"),
             QStringLiteral("com.ua"),
             QStringLiteral("blogspot.com"),
             QStringLiteral("pages.dev"),
             QStringLiteral("vercel.app"),
             QStringLiteral("co.at"),
             QStringLiteral("com.es"),
         }) {
        bool ok = true;
        (void)RavelConfig::normalizeAutomationDomainPattern(badSuffix, &ok);
        expect(!ok, QStringLiteral("reject bare public suffix '%1'").arg(badSuffix));
    }
    for (QString const& goodHost : QStringList {
             QStringLiteral("myorg.github.io"),
             QStringLiteral("myapp.herokuapp.com"),
             QStringLiteral("news.com.ua"),
         }) {
        bool ok = false;
        QString const res = RavelConfig::normalizeAutomationDomainPattern(goodHost, &ok);
        expect(ok && res == goodHost, QStringLiteral("accept concrete domain '%1'").arg(goodHost));
    }

    // M1: Trusted federated SSO allowlist must stay strict and HTTPS-only
    expect(AuthReadPolicy::isTrustedFederatedSsoUrl(QStringLiteral("https://accounts.google.com/v3/signin")),
        QStringLiteral("trusted federated SSO accepts https://accounts.google.com"));
    expect(AuthReadPolicy::isTrustedFederatedSsoUrl(QStringLiteral("https://www.amazon.com/ap/signin")),
        QStringLiteral("trusted federated SSO accepts https://www.amazon.com/ap/signin"));
    expect(!AuthReadPolicy::isTrustedFederatedSsoUrl(QStringLiteral("http://accounts.google.com/v3/signin")),
        QStringLiteral("trusted federated SSO rejects plain http"));
    expect(!AuthReadPolicy::isTrustedFederatedSsoUrl(QStringLiteral("https://login.attacker.test/signin")),
        QStringLiteral("trusted federated SSO rejects arbitrary login.attacker.test"));
    expect(!AuthReadPolicy::isTrustedFederatedSsoUrl(QStringLiteral("http://localhost:8080/login")),
        QStringLiteral("trusted federated SSO rejects localhost /login"));
}

void testLoginAndCaptchaClassifier()
{
    // Login/SSO URL detection
    for (QString const& loginUrl : QStringList {
             QStringLiteral("https://www.netflix.com/login"),
             QStringLiteral("https://www.example.com/signin?next=/home"),
             QStringLiteral("https://www.amazon.com/ap/signin"),
             QStringLiteral("https://accounts.google.com/v3/signin"),
             QStringLiteral("https://auth.example.com/authorize"),
             QStringLiteral("https://login.example.com/"),
             QStringLiteral("https://signin.example.com/step1"),
             QStringLiteral("https://id.example.com/oauth"),
         }) {
        expect(AuthReadPolicy::isLoginOrSsoUrl(loginUrl),
            QStringLiteral("detect login/SSO URL '%1'").arg(loginUrl));
        expect(AuthReadPolicy::classifyPageAttention(loginUrl, 200, QStringLiteral("Page"), QStringLiteral("Hello"), false, false)
                == PageAttentionKind::LoginRequired,
            QStringLiteral("classify login URL '%1' as LoginRequired").arg(loginUrl));
    }

    // HTTP 401/403 -> LoginRequired
    expect(AuthReadPolicy::classifyPageAttention(QStringLiteral("https://netflix.com/browse"), 401, QStringLiteral("Browse"), QStringLiteral("Body"), false, false)
            == PageAttentionKind::LoginRequired,
        QStringLiteral("HTTP 401 classified as LoginRequired"));
    expect(AuthReadPolicy::classifyPageAttention(QStringLiteral("https://netflix.com/browse"), 403, QStringLiteral("Browse"), QStringLiteral("Body"), false, false)
            == PageAttentionKind::LoginRequired,
        QStringLiteral("HTTP 403 classified as LoginRequired"));

    // Password-only wall heuristic -> LoginRequired
    expect(AuthReadPolicy::classifyPageAttention(QStringLiteral("https://netflix.com/browse"), 200, QStringLiteral("Sign In"), QStringLiteral("Enter password"), true, false)
            == PageAttentionKind::LoginRequired,
        QStringLiteral("password wall classified as LoginRequired"));

    // CAPTCHA / Cloudflare Turnstile / reCAPTCHA / hCaptcha -> Captcha (NEVER bypass!)
    expect(AuthReadPolicy::classifyPageAttention(QStringLiteral("https://netflix.com/browse"), 200, QStringLiteral("Just a moment..."), QStringLiteral("Checking..."), false, false)
            == PageAttentionKind::Captcha,
        QStringLiteral("Cloudflare Just a moment classified as Captcha"));
    expect(AuthReadPolicy::classifyPageAttention(QStringLiteral("https://netflix.com/browse"), 200, QStringLiteral("Security"), QStringLiteral("Please verify you are human"), false, false)
            == PageAttentionKind::Captcha,
        QStringLiteral("Verify you are human classified as Captcha"));
    expect(AuthReadPolicy::classifyPageAttention(QStringLiteral("https://netflix.com/browse"), 200, QStringLiteral("Normal Title"), QStringLiteral("Normal body"), false, true)
            == PageAttentionKind::Captcha,
        QStringLiteral("DOM captcha marker classified as Captcha"));

    // Clean signed-in page -> None
    expect(AuthReadPolicy::classifyPageAttention(QStringLiteral("https://www.netflix.com/browse"), 200, QStringLiteral("Home - Netflix"), QStringLiteral("Continue Watching: Severance"), false, false)
            == PageAttentionKind::None,
        QStringLiteral("normal signed-in page classified as None"));
}

void testPolicyAndReadOnlyGuard()
{
    RavelConfig cfg(false);
    expect(cfg.loadFromTomlStrings(QStringLiteral(
        "[automation]\n"
        "enabled = false\n"
        "[automation.spaces.automation]\n"
        "trust = \"read-only\"\n"
        "allow_agent_auth = true\n"
        "allowed_domains = [\"netflix.com\"]\n")),
        QStringLiteral("load disabled config"));

    // Global kill switch off -> automation_disabled
    PolicyDecision d0 = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://netflix.com/browse"));
    expect(!d0.allowed && d0.status == QStringLiteral("denied") && d0.reason == QStringLiteral("automation_disabled"),
        QStringLiteral("kill switch denies with automation_disabled"));

    // Enable global automation
    cfg.setAutomationEnabled(true);

    // Missing space -> space_not_found
    PolicyDecision dMissing = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, false, QString(), QStringLiteral("Nope"), QStringLiteral("https://netflix.com/browse"));
    expect(!dMissing.allowed && dMissing.reason == QStringLiteral("space_not_found"),
        QStringLiteral("missing space returns space_not_found"));

    // allow_agent_auth = false -> auth_not_allowed
    cfg.setSpaceAutomationTrust(QStringLiteral("work"), QStringLiteral("read-only"));
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("work"), false);
    cfg.addSpaceAutomationDomain(QStringLiteral("work"), QStringLiteral("netflix.com"));
    PolicyDecision dNoAuth = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("work"), QStringLiteral("Work"), QStringLiteral("https://netflix.com/browse"));
    expect(!dNoAuth.allowed && dNoAuth.reason == QStringLiteral("auth_not_allowed"),
        QStringLiteral("allow_agent_auth=false denies with auth_not_allowed"));

    // Non-allowlisted domain -> domain_not_allowed
    PolicyDecision dBadDom = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://evil.com/phish"));
    expect(!dBadDom.allowed && dBadDom.reason == QStringLiteral("domain_not_allowed"),
        QStringLiteral("unlisted domain denies with domain_not_allowed"));

    // Valid allowlisted domain -> allowed
    PolicyDecision dOk = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://www.netflix.com/browse"));
    expect(dOk.allowed, QStringLiteral("valid allowlisted domain allowed"));

    // Read-only Space blocks mutating commands with read_only_violation
    for (QString const& cmd : QStringList { QStringLiteral("click"), QStringLiteral("fill"), QStringLiteral("type"), QStringLiteral("eval"), QStringLiteral("submit") }) {
        PolicyDecision m = AuthReadPolicy::evaluateSpaceMutationPolicy(
            &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), cmd);
        expect(!m.allowed && m.status == QStringLiteral("denied") && m.reason == QStringLiteral("read_only_violation"),
            QStringLiteral("read-only Space rejects '%1' with read_only_violation").arg(cmd));
    }
}

void testZeroSocketWhenDisabledAndDynamicBinding()
{
    QTemporaryDir tmp(QStringLiteral("/tmp/rav-ar-XXXXXX"));
    expect(tmp.isValid(), QStringLiteral("temp dir valid for socket test"));
    QString const sockDir = tmp.filePath(QStringLiteral("rt/ravel"));
    QString const sockPath = sockDir + QStringLiteral("/automation.sock");

    RavelConfig cfg(false);
    expect(!cfg.automationEnabled(), QStringLiteral("automation starts disabled"));

    AutomationServer server;
    server.bindDynamicConfig(sockPath, &cfg);

    // Zero socket and zero directory created when automation.enabled == false!
    expect(!server.isListening(), QStringLiteral("server must NOT listen when automation.enabled=false"));
    expect(!QFileInfo::exists(sockPath), QStringLiteral("automation.sock must NOT exist when disabled"));
    expect(!QFileInfo::exists(sockDir), QStringLiteral("socket dir must NOT be created when disabled"));

    // Flipping automation.enabled = true binds socket with 0700 dir & 0600 socket.
    cfg.setSpaceAutomationTrust(QStringLiteral("automation"), QStringLiteral("read-only"));
    cfg.setAutomationEnabled(true);
    expect(server.isListening(), QStringLiteral("server binds dynamically when automation.enabled=true"));
    expect(QFileInfo::exists(sockPath), QStringLiteral("automation.sock exists when enabled"));
    expect(fileMode(sockDir) == 0700, QStringLiteral("socket dir has 0700 perms"));
    expect(fileMode(sockPath) == 0600, QStringLiteral("automation.sock has 0600 perms"));

    // Send a mutating `click` command over the socket on a worker thread while pumping Qt loop.
    std::atomic<bool> done { false };
    QByteArray respLine;
    QString sendErr;
    bool sendOk = false;
    std::thread clientThread([&]() {
        QByteArray const req = R"({"version":1,"id":42,"command":{"type":"click","space":"automation"}})";
        sendOk = AutomationServer::sendRawRequest(sockPath, req, respLine, &sendErr, 3000);
        done.store(true, std::memory_order_release);
    });
    QElapsedTimer t;
    t.start();
    while (!done.load(std::memory_order_acquire) && t.elapsed() < 4000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        ::usleep(5000);
    }
    clientThread.join();

    expect(sendOk, QStringLiteral("sendRawRequest succeeded: %1").arg(sendErr));
    QJsonObject const env = QJsonDocument::fromJson(respLine).object();
    QJsonObject const payload = env.value(QStringLiteral("result")).toObject().value(QStringLiteral("payload")).toObject();
    expect(payload.value(QStringLiteral("status")).toString() == QStringLiteral("denied"),
        QStringLiteral("click on read-only space returns denied"));
    expect(payload.value(QStringLiteral("reason")).toString() == QStringLiteral("read_only_violation"),
        QStringLiteral("click on read-only space returns read_only_violation"));

    // Turning automation.enabled back to false immediately unbinds and removes automation.sock!
    cfg.setAutomationEnabled(false);
    expect(!server.isListening(), QStringLiteral("server unbinds immediately when disabled"));
    expect(!QFileInfo::exists(sockPath), QStringLiteral("automation.sock unlinked when disabled"));
}

void testInFlightCancelReturnsShellNotRunningAndSpaceMigration()
{
    // S5: Mid-read server stop() returns structured shell_not_running JSON instead of silent EOF.
    class HangingStubBackend final : public Ravel::AuthReadBackend {
    public:
        CompletionCallback pendingCb;
        void startAuthRead(Ravel::AuthReadRequestParams const&, CompletionCallback callback) override
        {
            pendingCb = std::move(callback);
        }
        QJsonObject handleOpenVisible(QString const&, QString const&) override { return {}; }
        QJsonObject handleSpaceAction(QString const&, QString const&) override { return {}; }
        void cancelAll() override
        {
            if (pendingCb) {
                auto cb = std::move(pendingCb);
                cb(AuthReadPolicy::buildDeniedOrErrorJson(
                    QStringLiteral("error"),
                    QStringLiteral("shell_not_running"),
                    QStringLiteral("Server stopped mid-read.")));
            }
        }
    };

    QTemporaryDir tmp(QStringLiteral("/tmp/rav-ar-XXXXXX"));
    expect(tmp.isValid(), QStringLiteral("temp dir valid for S5/S6/S7 test"));
    QString const sockPath = tmp.filePath(QStringLiteral("rt/ravel/automation.sock"));

    RavelConfig cfg(false);
    cfg.setAutomationEnabled(true);
    HangingStubBackend stub;
    AutomationServer server;
    server.setConfig(&cfg);
    server.setAuthReadService(&stub);
    expect(server.startListening(sockPath), QStringLiteral("server listening for S5 test"));

    std::atomic<bool> done { false };
    QByteArray respLine;
    QString sendErr;
    bool sendOk = false;
    std::thread clientThread([&]() {
        QByteArray const req = R"({"version":1,"id":77,"command":{"type":"read","auth":true,"space":"automation","url":"https://example.com/"}})";
        sendOk = AutomationServer::sendRawRequest(sockPath, req, respLine, &sendErr, 3000);
        done.store(true, std::memory_order_release);
    });
    QElapsedTimer t;
    t.start();
    while (!stub.pendingCb && t.elapsed() < 2000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        ::usleep(5000);
    }
    expect(static_cast<bool>(stub.pendingCb), QStringLiteral("stub received in-flight auth read"));
    server.stop();
    while (!done.load(std::memory_order_acquire) && t.elapsed() < 4000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        ::usleep(5000);
    }
    clientThread.join();
    expect(sendOk, QStringLiteral("in-flight client received clean reply on stop(): %1").arg(sendErr));
    QJsonObject const env = QJsonDocument::fromJson(respLine).object();
    QJsonObject const payload = env.value(QStringLiteral("result")).toObject().value(QStringLiteral("payload")).toObject();
    expect(payload.value(QStringLiteral("status")).toString() == QStringLiteral("error")
            && payload.value(QStringLiteral("reason")).toString() == QStringLiteral("shell_not_running"),
        QStringLiteral("mid-read stop returns structured shell_not_running"));

    // S6 & S7: Legacy name-key migration preserves domains and removes old section; policy deletion removes config section.
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    {
        QFile f(cfgPath);
        expect(f.open(QIODevice::WriteOnly), QStringLiteral("create S6/S7 config.toml"));
        f.write("[automation]\nenabled = true\n\n[automation.spaces.work]\ntrust = \"read-only\"\nallow_agent_auth = true\nallowed_domains = [\"netflix.com\"]\n");
    }
    RavelConfig diskCfg(false);
    diskCfg.loadFromPaths(cfgPath, themePath, false);
    diskCfg.setPersistenceEnabled(true);
    // Strict ID lookup: space-1 does NOT match [automation.spaces.work] before migration
    expect(diskCfg.spaceAutomationTrust(QStringLiteral("space-1"), QStringLiteral("Work")) == QStringLiteral("off"),
        QStringLiteral("strict ID lookup does not silently match renamed display name"));
    // Migrate legacy "work" -> "space-1"
    expect(diskCfg.migrateSpaceAutomationPolicy(QStringLiteral("work"), QStringLiteral("space-1")),
        QStringLiteral("migrateSpaceAutomationPolicy succeeds"));
    diskCfg.flushPendingWrites();
    expect(diskCfg.spaceAutomationTrust(QStringLiteral("space-1")) == QStringLiteral("read-only")
            && diskCfg.spaceAutomationAllowAuth(QStringLiteral("space-1"))
            && diskCfg.spaceAutomationAllowedDomains(QStringLiteral("space-1")) == QStringList { QStringLiteral("netflix.com") },
        QStringLiteral("migrated policy preserves trust, allow_agent_auth, and allowed_domains"));
    expect(!diskCfg.configuredAutomationSpaceKeys().contains(QStringLiteral("work")),
        QStringLiteral("old legacy key removed after migration"));

    // Reload from disk and verify [automation.spaces.work] is gone and [automation.spaces.space-1] persisted cleanly
    RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    expect(reloaded.configuredAutomationSpaceKeys() == QStringList { QStringLiteral("space-1") },
        QStringLiteral("disk config has only migrated space-1 key"));
    expect(reloaded.spaceAutomationAllowedDomains(QStringLiteral("space-1")) == QStringList { QStringLiteral("netflix.com") },
        QStringLiteral("reloaded space-1 preserves allowed_domains"));

    // Delete space-1 policy -> removed in memory and on disk
    diskCfg.removeSpaceAutomationPolicy(QStringLiteral("space-1"));
    diskCfg.flushPendingWrites();
    RavelConfig reloadedAfterDelete(false);
    reloadedAfterDelete.loadFromPaths(cfgPath, themePath, false);
    expect(reloadedAfterDelete.configuredAutomationSpaceKeys().isEmpty(),
        QStringLiteral("removeSpaceAutomationPolicy removes section from memory and config.toml"));
}

}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-auth-read-tests"));

    testConfigParsingSavingAndParity();
    testDomainAllowlistAndUrlValidation();
    testLoginAndCaptchaClassifier();
    testPolicyAndReadOnlyGuard();
    testZeroSocketWhenDisabledAndDynamicBinding();
    testInFlightCancelReturnsShellNotRunningAndSpaceMigration();

    if (g_failures > 0) {
        std::cerr << g_failures << " ravel-auth-read-tests failure(s)\n";
        return 1;
    }
    std::cout << "All ravel-auth-read-tests passed!\n";
    return 0;
}
