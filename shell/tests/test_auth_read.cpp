#include "automation/AgentBridgeService.h"
#include "automation/AuthReadPolicy.h"
#include "automation/AutomationServer.h"
#include "config/RavelConfig.h"
#include "engine/HeadlessRunner.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <functional>
#include <iostream>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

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

// Resolves `hosts` through the background path and waits (running the event loop) until
// its completion callback has been delivered on this thread.
bool resolveHostsInBackgroundAndWait(QStringList const& hosts)
{
    QEventLoop loop;
    QObject context;
    bool done = false;
    AuthReadPolicy::resolvePublicWebHostsInBackground(hosts, &context, [&]() {
        done = true;
        loop.quit();
    });
    if (!done) {
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return done;
}

void drainEventsFor(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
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
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("https://www.netflix.com/settings/viewed")),
        QStringLiteral("duplicate domain after URL auto-trim ignored"));
    expect(cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("https://music.youtube.com/watch?v=abc")),
        QStringLiteral("addSpaceAutomationDomain extracts subdomain from full URL"));
    expect(cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("www.amazon.com/gp/css/order-history")),
        QStringLiteral("addSpaceAutomationDomain extracts domain from host+path and strips www."));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("netflix.com:443")),
        QStringLiteral("reject port in domain"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("https://netflix.com:8443/x")),
        QStringLiteral("reject explicit port in URL"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("https://netflix.com:/x")),
        QStringLiteral("reject empty trailing port in URL"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("https://user:pass@netflix.com/foo")),
        QStringLiteral("reject userinfo in URL"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("user@netflix.com")),
        QStringLiteral("reject userinfo in domain"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("javascript:alert(1)")),
        QStringLiteral("reject javascript: scheme"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("file:///etc/passwd")),
        QStringLiteral("reject file:// scheme"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("https://github.io/user/repo")),
        QStringLiteral("reject bare hosting suffix URL"));
    expect(!cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("https://www.co.uk/page")),
        QStringLiteral("reject www.<public-suffix> URL"));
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
            == QStringList { QStringLiteral("netflix.com"), QStringLiteral("youtube.com"), QStringLiteral("localhost"), QStringLiteral("127.0.0.1"), QStringLiteral("music.youtube.com"), QStringLiteral("amazon.com") },
        QStringLiteral("reloaded allowed_domains exact (clean hosts persisted, never raw URLs)"));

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
    expect(strict.loadFromTomlStrings(QStringLiteral("[automation.spaces.auto]\nunknown_key = true\n"))
            && strict.configWarnings() == QStringList { QStringLiteral("automation.spaces.auto.unknown_key") },
        QStringLiteral("unknown field in space table ignored with a warning (RAV-6)"));
    expect(!strict.loadFromTomlStrings(QStringLiteral("[automation.spaces.auto]\nallowed_domains = [\"*.netflix.com\"]\n")),
        QStringLiteral("reject wildcard domain in TOML"));
    expect(!strict.loadFromTomlStrings(QStringLiteral("[automation.spaces.auto]\nallowed_domains = [\"com\"]\n")),
        QStringLiteral("reject bare TLD in TOML"));
    expect(!strict.loadFromTomlStrings(QStringLiteral("[automation.spaces.auto]\nallowed_domains = [\"https://netflix.com\"]\n")),
        QStringLiteral("reject raw URL scheme in TOML config on disk"));
    expect(!strict.loadFromTomlStrings(QStringLiteral("[automation.spaces.auto]\nallowed_domains = [\"netflix.com:443\"]\n")),
        QStringLiteral("reject port in TOML config on disk"));

    // Strict pattern helper still rejects schemes/ports directly (used for TOML & policy).
    {
        bool ok = true;
        (void)RavelConfig::normalizeAutomationDomainPattern(QStringLiteral("https://netflix.com"), &ok);
        expect(!ok, QStringLiteral("normalizeAutomationDomainPattern rejects scheme"));
        ok = true;
        (void)RavelConfig::normalizeAutomationDomainPattern(QStringLiteral("netflix.com:443"), &ok);
        expect(!ok, QStringLiteral("normalizeAutomationDomainPattern rejects port"));
    }

    // RAV-37 user input URL auto-trim helper (automation & fallback modes).
    {
        struct Case {
            QString input;
            QString expected;
        };
        for (Case const& c : std::vector<Case> {
                 { QStringLiteral("https://www.netflix.com/settings/viewed"), QStringLiteral("netflix.com") },
                 { QStringLiteral("https://www.youtube.com/feed/history?foo=bar#baz"), QStringLiteral("youtube.com") },
                 { QStringLiteral("https://www.youtube.com/@mkbhd/videos"), QStringLiteral("youtube.com") },
                 { QStringLiteral("https://music.youtube.com/watch?v=abc"), QStringLiteral("music.youtube.com") },
                 { QStringLiteral("www.amazon.com/gp/css/order-history"), QStringLiteral("amazon.com") },
                 { QStringLiteral("http://localhost/test"), QStringLiteral("localhost") },
                 { QStringLiteral("http://127.0.0.1/status"), QStringLiteral("127.0.0.1") },
                 { QStringLiteral("https://en.wikipedia.org/wiki/Special:Search"), QStringLiteral("en.wikipedia.org") },
                 { QStringLiteral("https://www.example.co.uk/page"), QStringLiteral("example.co.uk") },
                 { QStringLiteral("  HTTPS://WWW.Netflix.COM/browse  "), QStringLiteral("netflix.com") },
             }) {
            bool ok = false;
            QString const got = RavelConfig::extractAutomationDomainFromUserInput(c.input, &ok);
            expect(ok && got == c.expected,
                QStringLiteral("extractAutomationDomainFromUserInput('%1') == '%2' (got '%3', ok=%4)")
                    .arg(c.input, c.expected, got)
                    .arg(ok ? "true" : "false"));
        }

        for (QString const& bad : QStringList {
                 QStringLiteral("https://user:pass@netflix.com/foo"),
                 QStringLiteral("https://@netflix.com/foo"),
                 QStringLiteral("user@netflix.com"),
                 QStringLiteral("javascript:alert(1)"),
                 QStringLiteral("file:///etc/passwd"),
                 QStringLiteral("data:text/html,<h1>hi</h1>"),
                 QStringLiteral("ravel://settings"),
                 QStringLiteral("ftp://netflix.com/file"),
                 QStringLiteral("https://github.io/user/repo"),
                 QStringLiteral("https://www.github.io/user/repo"),
                 QStringLiteral("https://herokuapp.com/app"),
                 QStringLiteral("https://blogspot.com/post"),
                 QStringLiteral("https://www.co.uk/page"),
                 QStringLiteral("www.co.uk"),
                 QStringLiteral("www.com"),
                 QStringLiteral("www.localhost"),
                 QStringLiteral("https://netflix.com/has space"),
                 QStringLiteral("https://netflix.com/\ninjected"),
                 QStringLiteral("https://192.168.1.1/admin"),
                 QStringLiteral("https://netflix.com:8443/x"),
                 QStringLiteral("https://netflix.com:/x"),
                 QStringLiteral("netflix.com:443"),
                 QStringLiteral("http://localhost:3000/test"),
                 QStringLiteral("https://netflix.com:99999/foo"),
                 QStringLiteral("*.netflix.com"),
                 QStringLiteral("//netflix.com/path"),
             }) {
            bool ok = true;
            QString const got = RavelConfig::extractAutomationDomainFromUserInput(bad, &ok);
            expect(!ok && got.isEmpty(),
                QStringLiteral("extractAutomationDomainFromUserInput rejects '%1' (got '%2')")
                    .arg(bad, got));
        }

        // Fallback domain extraction also auto-trims URLs while preserving wildcards.
        bool fbOk = false;
        expect(RavelConfig::extractFallbackDomainFromUserInput(QStringLiteral("https://www.netflix.com/settings/viewed"), &fbOk)
                    == QStringLiteral("netflix.com")
                && fbOk,
            QStringLiteral("extractFallbackDomainFromUserInput trims full URL to netflix.com"));
        expect(RavelConfig::extractFallbackDomainFromUserInput(QStringLiteral("*.spotify.com"), &fbOk)
                    == QStringLiteral("*.spotify.com")
                && fbOk,
            QStringLiteral("extractFallbackDomainFromUserInput preserves *.spotify.com wildcard"));
        expect(RavelConfig::extractFallbackDomainFromUserInput(QStringLiteral("https://user:pass@netflix.com/foo"), &fbOk).isEmpty()
                && !fbOk,
            QStringLiteral("extractFallbackDomainFromUserInput rejects userinfo URL"));
        expect(RavelConfig::extractFallbackDomainFromUserInput(QStringLiteral("javascript:alert(1)"), &fbOk).isEmpty()
                && !fbOk,
            QStringLiteral("extractFallbackDomainFromUserInput rejects javascript: URL"));
        expect(RavelConfig::extractFallbackDomainFromUserInput(QStringLiteral("https://www.co.uk/page"), &fbOk).isEmpty()
                && !fbOk,
            QStringLiteral("extractFallbackDomainFromUserInput rejects www.co.uk URL"));
    }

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
    auto const pair = &AuthReadPolicy::sameSharedSite;
    expect(pair("https://www.example.com", "https://example.com")
            && pair("https://example.com", "https://WWW.Example.COM")
            && pair("https://example.co.uk:8080", "https://www.example.co.uk:8080"),
        QStringLiteral("RAV-559 only the exact www pair on one scheme and port"));
    expect(!pair("https://example.com", "https://other.example.com")
            && !pair("https://www.example.com", "https://evil.example")
            && !pair("https://docs.google.com", "https://accounts.google.com")
            && !pair("https://news.example.com", "https://www.news.example.com")
            && !pair("https://co.uk", "https://www.co.uk")
            && !pair("https://example.com", "http://www.example.com")
            && !pair("https://example.com", "https://www.example.com:8443")
            && !pair("https://localhost", "https://www.localhost")
            && !pair("https://router", "https://www.router")
            && !pair("https://8.8.8.8", "https://www.8.8.8.8")
            && !pair("http://127.0.0.1", "http://www.127.0.0.1")
            && !pair("http://169.254.1.2", "http://www.169.254.1.2"),
        QStringLiteral("RAV-559 no sibling, public suffix, downgrade, port change or local/IP alias"));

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
             QStringLiteral("https://netflix.com:0/browse"),
             QStringLiteral("https://netflix.com:65536/browse"),
             QStringLiteral("http://127.0.0.1:99999/dashboard"),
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
             QStringLiteral("https://example.com/a/..//login"),
             QStringLiteral("https://example.com/./signin"),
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

    for (QString const& key : { QStringLiteral("Enter"), QStringLiteral("Space"), QStringLiteral("Tab") }) {
        int requests = 0;
        auto const requestAttention = [&] { ++requests; return true; };
        for (QString const& url : { QStringLiteral("https://example.com/login"), QStringLiteral("https://id.example.com/oauth") }) {
            auto const refusal = Ravel::AgentBridgeService::keyRefusal(key, url, QStringLiteral("Automation"), requestAttention);
            expect(refusal && !refusal->value(QStringLiteral("ok")).toBool(true)
                    && refusal->value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
                    && refusal->value(QStringLiteral("reason")).toString() == QStringLiteral("login_required")
                    && refusal->value(QStringLiteral("attention_requested")).toBool(),
                QStringLiteral("RAV-464 key %1 requires the person on %2").arg(key, url));
        }
        expect(!Ravel::AgentBridgeService::keyRefusal(key, QStringLiteral("https://example.com/docs"), QStringLiteral("Automation"), requestAttention)
                && requests == 2,
            QStringLiteral("RAV-464 key %1 still works on ordinary pages without requesting attention").arg(key));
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

    // RAV-40: spaceAutomationMatchingDomain returns exact matching pattern or empty when blocked
    expect(cfg.spaceAutomationMatchingDomain(QStringLiteral("automation"), QStringLiteral("https://www.netflix.com/browse"))
            == QStringLiteral("netflix.com"),
        QStringLiteral("spaceAutomationMatchingDomain returns parent pattern netflix.com for www.netflix.com"));
    expect(cfg.spaceAutomationMatchingDomain(QStringLiteral("automation"), QStringLiteral("https://evil.com/phish")).isEmpty(),
        QStringLiteral("spaceAutomationMatchingDomain returns empty string for blocked domain"));
    cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("127.0.0.1"));
    expect(cfg.spaceAutomationMatchingDomain(QStringLiteral("automation"), QStringLiteral("http://127.0.0.1:8080/popouts-page"))
            == QStringLiteral("127.0.0.1"),
        QStringLiteral("spaceAutomationMatchingDomain returns exact loopback pattern 127.0.0.1"));
    cfg.removeSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("127.0.0.1"));
    expect(cfg.spaceAutomationMatchingDomain(QStringLiteral("automation"), QStringLiteral("http://127.0.0.1:8080/popouts-page")).isEmpty(),
        QStringLiteral("spaceAutomationMatchingDomain returns empty after removing 127.0.0.1"));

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

struct SocketReply {
    bool ok = false;
    QByteArray bytes;
    QString error;
};

SocketReply sendWhilePumping(QString const& sockPath, QByteArray const& req, int timeoutMs, int sliceMs,
    std::function<void(QElapsedTimer const&)> const& whileInFlight = nullptr)
{
    SocketReply reply;
    std::atomic<bool> done { false };
    std::thread clientThread([&]() {
        reply.ok = AutomationServer::sendRawRequest(sockPath, req, reply.bytes, &reply.error, 3000);
        done.store(true, std::memory_order_release);
    });
    QElapsedTimer timer;
    timer.start();
    if (whileInFlight)
        whileInFlight(timer);
    while (!done.load(std::memory_order_acquire) && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, sliceMs);
        ::usleep(5000);
    }
    clientThread.join();
    return reply;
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
    QByteArray const req = R"({"version":1,"id":42,"command":{"type":"click","space":"automation"}})";
    auto const [sendOk, respLine, sendErr] = sendWhilePumping(sockPath, req, 4000, 15);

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

    QByteArray const req = R"({"version":1,"id":77,"command":{"type":"read","auth":true,"space":"automation","url":"https://example.com/"}})";
    auto const [sendOk, respLine, sendErr] = sendWhilePumping(sockPath, req, 4000, 10, [&](QElapsedTimer const& t) {
        while (!stub.pendingCb && t.elapsed() < 2000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            ::usleep(5000);
        }
        expect(static_cast<bool>(stub.pendingCb), QStringLiteral("stub received in-flight auth read"));
        server.stop();
    });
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
    expect(!diskCfg.automationEnabled() && !diskCfg.spaceAutomationAllowAuth("space-1"),
        QStringLiteral("External name-based policy cannot enable automation or pass permissions to a Space"));
    expect(diskCfg.spaceAutomationTrust("space-1", "work") == "off"
            && diskCfg.spaceAutomationAllowedDomains("space-1", "work").isEmpty(),
        QStringLiteral("matching the old slug exactly never transfers trust or allowed sites"));
    diskCfg.removeSpaceAutomationPolicy(QStringLiteral("work"));
    diskCfg.flushPendingWrites();
    RavelConfig reloadedAfterDelete(false);
    reloadedAfterDelete.loadFromPaths(cfgPath, themePath, false);
    expect(reloadedAfterDelete.configuredAutomationSpaceKeys().isEmpty(),
        QStringLiteral("removeSpaceAutomationPolicy removes section from memory and config.toml"));
}

void testSlowNonReadingClientWriteDeadlineClosesCleanly()
{
    // S4 regression test: a slow/non-reading client whose response fills the kernel Unix socket
    // buffer MUST be closed cleanly at the write deadline without splicing a second timeout JSON
    // envelope or leaking client slots (even across all 16 concurrent slots!).
    class LargePayloadStubBackend final : public Ravel::AuthReadBackend {
    public:
        QString largeBody { 2 * 1024 * 1024, QLatin1Char('A') };
        void startAuthRead(Ravel::AuthReadRequestParams const& params, CompletionCallback callback) override
        {
            if (callback) {
                callback(AuthReadPolicy::buildSuccessJson(
                    params.space,
                    params.url,
                    params.url,
                    QStringLiteral("Large Response"),
                    largeBody,
                    QStringLiteral("ok"),
                    QJsonObject {},
                    false,
                    false));
            }
        }
        QJsonObject handleOpenVisible(QString const&, QString const&) override { return {}; }
        QJsonObject handleSpaceAction(QString const&, QString const&) override { return {}; }
        void cancelAll() override { }
    };

    QTemporaryDir tmp(QStringLiteral("/tmp/rav-ar-XXXXXX"));
    expect(tmp.isValid(), QStringLiteral("temp dir valid for S4 slow-client test"));
    QString const sockPath = tmp.filePath(QStringLiteral("rt/ravel/automation.sock"));

    RavelConfig cfg(false);
    cfg.setAutomationEnabled(true);
    cfg.setSpaceAutomationTrust(QStringLiteral("automation"), QStringLiteral("read-only"));
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("automation"), true);
    cfg.setSpaceLoginsMode(QStringLiteral("automation"), QStringLiteral("own"));
    cfg.setSpaceAutomationAllowedDomains(QStringLiteral("automation"), { QStringLiteral("example.com") });
    LargePayloadStubBackend stub;
    AutomationServer server;
    server.setConfig(&cfg);
    server.setAuthReadService(&stub);
    server.setWriteTimeoutForTesting(150);
    expect(server.startListening(sockPath), QStringLiteral("server listening for S4 slow-client test"));

    auto connectSlowClient = [&]() -> int {
        int const fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            return -1;
        int const rcvBuf = 4096;
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvBuf, sizeof(rcvBuf));
        sockaddr_un addr {};
        addr.sun_family = AF_UNIX;
        QByteArray const pathBytes = QFile::encodeName(sockPath);
        if (static_cast<size_t>(pathBytes.size()) >= sizeof(addr.sun_path)) {
            ::close(fd);
            return -1;
        }
        std::memcpy(addr.sun_path, pathBytes.constData(), static_cast<size_t>(pathBytes.size()));
        if (::connect(fd, reinterpret_cast<sockaddr const*>(&addr), sizeof(addr)) != 0) {
            ::close(fd);
            return -1;
        }
        QByteArray const req = "{\"version\":1,\"id\":101,\"command\":{\"type\":\"read\",\"auth\":true,\"space\":\"automation\",\"url\":\"https://example.com/\"}}\n";
        ssize_t const written = ::send(fd, req.constData(), static_cast<size_t>(req.size()), MSG_NOSIGNAL);
        if (written != req.size()) {
            ::close(fd);
            return -1;
        }
        return fd;
    };

    // 1. Single slow non-reading client hits EAGAIN -> enters writing state -> closed cleanly at deadline.
    int const slowFd = connectSlowClient();
    expect(slowFd >= 0, QStringLiteral("connected slow non-reading client"));

    QElapsedTimer t;
    t.start();
    bool sawBlockedWrite = false;
    while (t.elapsed() < 80) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (server.activeClientCount() == 1)
            sawBlockedWrite = true;
        ::usleep(5000);
    }
    expect(sawBlockedWrite, QStringLiteral("slow client entered active writing state while kernel buffer full"));

    // Wait past the 150ms write deadline -> server must destroy client cleanly.
    while (server.activeClientCount() > 0 && t.elapsed() < 1500) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        ::usleep(5000);
    }
    expect(server.activeClientCount() == 0, QStringLiteral("slow client destroyed cleanly at write deadline (slots == 0)"));

    // Drain slowFd until EOF; verify server closed it and spliced ZERO timeout JSON!
    QByteArray drained;
    bool hitEof = false;
    char buf[8192];
    QElapsedTimer drainTimer;
    drainTimer.start();
    while (drainTimer.elapsed() < 1000) {
        struct pollfd pfd {};
        pfd.fd = slowFd;
        pfd.events = POLLIN | POLLHUP;
        int const pr = ::poll(&pfd, 1, 100);
        if (pr <= 0)
            break;
        ssize_t const n = ::recv(slowFd, buf, sizeof(buf), 0);
        if (n > 0) {
            drained.append(buf, static_cast<qsizetype>(n));
            continue;
        }
        if (n == 0 || (n < 0 && errno == ECONNRESET)) {
            hitEof = true;
            break;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
    ::close(slowFd);
    expect(hitEof, QStringLiteral("slow client socket hit EOF after server write deadline"));
    expect(!drained.isEmpty(), QStringLiteral("slow client received partial response prefix before cutoff"));

    // RAV-579 SEC-04: changing automation policy while an auth_read response is queued/writing
    // must immediately abort chunk delivery via AutomationServer's canDeliver guard!
    server.setWriteTimeoutForTesting(2000);
    int const policyAbortFd = connectSlowClient();
    expect(policyAbortFd >= 0, QStringLiteral("SEC-04 connected slow client for mid-write policy revocation"));
    QElapsedTimer abortTimer;
    abortTimer.start();
    bool enteredWrite = false;
    while (abortTimer.elapsed() < 200) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        if (server.activeClientCount() == 1) {
            enteredWrite = true;
            break;
        }
        ::usleep(5000);
    }
    expect(enteredWrite, QStringLiteral("SEC-04 slow auth_read client entered active writing state"));
    cfg.setSpaceAutomationAllowedDomains(QStringLiteral("automation"), {});
    QElapsedTimer revokeTimer;
    revokeTimer.start();
    // Drain slightly so socket becomes writable again and triggers flushClientWrite -> canDeliver().
    char scratch[4096];
    while (server.activeClientCount() > 0 && revokeTimer.elapsed() < 800) {
        (void)::recv(policyAbortFd, scratch, sizeof(scratch), MSG_DONTWAIT);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        ::usleep(5000);
    }
    ::close(policyAbortFd);
    expect(server.activeClientCount() == 0 && revokeTimer.elapsed() < 800,
        QStringLiteral("SEC-04 mid-write Space allowlist revocation aborts auth_read delivery before 2s write timeout"));
    cfg.setSpaceAutomationAllowedDomains(QStringLiteral("automation"), { QStringLiteral("example.com") });
    server.setWriteTimeoutForTesting(150);

    // RAV-579 SEC-06: subreapers & session managers must never be used as shared parent_job owners.
    expect(AutomationServer::isUnsafeParentJobComm("systemd")
            && AutomationServer::isUnsafeParentJobComm("init")
            && AutomationServer::isUnsafeParentJobComm("dbus-daemon")
            && AutomationServer::isUnsafeParentJobComm("gnome-session-b")
            && AutomationServer::isUnsafeParentJobComm("plasma-session")
            && AutomationServer::isUnsafeParentJobComm("Hyprland")
            && AutomationServer::isUnsafeParentJobComm("")
            && !AutomationServer::isUnsafeParentJobComm("bash")
            && !AutomationServer::isUnsafeParentJobComm("zsh")
            && !AutomationServer::isUnsafeParentJobComm("claude")
            && !AutomationServer::isUnsafeParentJobComm("ravel-cli"),
        QStringLiteral("SEC-06 isUnsafeParentJobComm rejects subreapers/session managers and allows normal shells/clients"));
    expect(!drained.contains("automation request timed out") && !drained.contains("\"code\":\"timeout\""),
        QStringLiteral("no spliced timeout JSON envelope written onto half-sent response"));

    // 2. Flood all 16 concurrent slots with non-reading clients -> all 16 expire cleanly -> 17th healthy client succeeds!
    std::vector<int> floodFds;
    floodFds.reserve(16);
    for (int i = 0; i < 16; ++i) {
        int const fd = connectSlowClient();
        expect(fd >= 0, QStringLiteral("connected flood slow client %1").arg(i));
        if (fd >= 0)
            floodFds.push_back(fd);
    }
    QElapsedTimer floodTimer;
    floodTimer.start();
    while (floodTimer.elapsed() < 60) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        ::usleep(5000);
    }
    while (server.activeClientCount() > 0 && floodTimer.elapsed() < 1500) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        ::usleep(5000);
    }
    expect(server.activeClientCount() == 0, QStringLiteral("all 16 non-reading client slots reclaimed cleanly after deadline"));
    for (int fd : floodFds)
        ::close(fd);

    // Subsequent healthy client connects and succeeds immediately!
    QByteArray const req = R"({"version":1,"id":202,"command":{"type":"ping"}})";
    auto const [pingOk, pingResp, pingErr] = sendWhilePumping(sockPath, req, 3000, 10);
    expect(pingOk, QStringLiteral("subsequent healthy client succeeded immediately: %1").arg(pingErr));
    QJsonObject const pingPayload = QJsonDocument::fromJson(pingResp).object()
                                        .value(QStringLiteral("result")).toObject()
                                        .value(QStringLiteral("payload")).toObject();
    expect(pingPayload.value(QStringLiteral("ok")).toBool(false),
        QStringLiteral("subsequent healthy client received valid pong"));
    expect(server.activeClientCount() == 0, QStringLiteral("zero leaked client slots after healthy client"));

    server.stop();
}

void testRav11bLiveTabPolicyAndAgentBridgeDispatch()
{
    RavelConfig cfg(false);
    expect(cfg.loadFromTomlStrings(QStringLiteral(
        "[automation]\n"
        "enabled = true\n"
        "[automation.spaces.ro]\n"
        "trust = \"read-only\"\n"
        "allowed_domains = [\"example.com\"]\n"
        "[automation.spaces.full]\n"
        "trust = \"full-control\"\n"
        "allowed_domains = [\"example.com\"]\n"
        "[automation.spaces.offspace]\n"
        "trust = \"off\"\n"
        "allowed_domains = [\"example.com\"]\n")),
        QStringLiteral("load rav11b policy config"));

    // Allow-listed keys only
    for (QString const& okKey : QStringList {
             QStringLiteral("Enter"), QStringLiteral("Tab"), QStringLiteral("Escape"),
             QStringLiteral("Backspace"), QStringLiteral("ArrowUp"), QStringLiteral("ArrowDown"),
             QStringLiteral("ArrowLeft"), QStringLiteral("ArrowRight"), QStringLiteral("Space"),
             "PageUp", "PageDown", "Home", "End", "Delete", "Shift+Tab", "Ctrl+A", "Ctrl+C", "Ctrl+V", "Ctrl+X", "Ctrl+Z", "Ctrl+Shift+Z" }) {
        expect(AuthReadPolicy::isAllowedAutomationKey(okKey),
            QStringLiteral("allow-listed key '%1' accepted").arg(okKey));
    }
    for (QString const& badKey : QStringList { QStringLiteral("Alt+F4"), QStringLiteral("Ctrl+W"), "Ctrl+Q", "Ctrl+L", "Ctrl+T", "Ctrl+N", "Ctrl+Shift+I", "Meta+A", "F1", QStringLiteral("F12"), QStringLiteral("") }) {
        expect(!AuthReadPolicy::isAllowedAutomationKey(badKey),
            QStringLiteral("disallowed key '%1' rejected").arg(badKey));
    }

    // New mutating commands recognized
    for (QString const& mut : QStringList { QStringLiteral("key"), QStringLiteral("wait"), QStringLiteral("split"), QStringLiteral("switch_space"), QStringLiteral("sleep_tab") }) {
        expect(AuthReadPolicy::isMutatingCommand(mut),
            QStringLiteral("mutating command '%1' recognized").arg(mut));
    }

    AuthReadPolicy::setHostResolverForTesting([](QString const&) {
        return std::vector<AuthReadPolicy::ResolvedAddress> { { false, 0x5db8d822u, {} } };
    });
    expect(resolveHostsInBackgroundAndWait({ QStringLiteral("example.com"), QStringLiteral("app.example.com") }),
        QStringLiteral("preflight allowlisted host"));
    // Live tab policy matrix
    PolicyDecision offDec = AuthReadPolicy::evaluateLiveTabPolicy(&cfg, true, QStringLiteral("offspace"), QStringLiteral("Off"), QStringLiteral("https://example.com/"), false);
    expect(!offDec.allowed && offDec.reason == QStringLiteral("space_trust_off"), QStringLiteral("off space denied with space_trust_off"));

    PolicyDecision roRead = AuthReadPolicy::evaluateLiveTabPolicy(&cfg, true, QStringLiteral("ro"), QStringLiteral("RO"), QStringLiteral("https://example.com/"), false);
    expect(roRead.allowed, QStringLiteral("read-only allows read/inspect on allowlisted host"));

    PolicyDecision roMut = AuthReadPolicy::evaluateLiveTabPolicy(&cfg, true, QStringLiteral("ro"), QStringLiteral("RO"), QStringLiteral("https://example.com/"), true);
    expect(!roMut.allowed && roMut.reason == QStringLiteral("read_only_violation"), QStringLiteral("read-only rejects mutation with read_only_violation"));

    PolicyDecision fullPaused = AuthReadPolicy::evaluateLiveTabPolicy(&cfg, true, QStringLiteral("full"), QStringLiteral("Full"), QStringLiteral("https://example.com/"), true, true);
    expect(!fullPaused.allowed && fullPaused.reason == QStringLiteral("paused_by_user"), QStringLiteral("paused full-control tab denied with paused_by_user"));

    PolicyDecision settingsBlocked = AuthReadPolicy::evaluateLiveTabPolicy(&cfg, true, QStringLiteral("full"), QStringLiteral("Full"), QStringLiteral("ravel://settings"), false);
    expect(!settingsBlocked.allowed && settingsBlocked.reason == QStringLiteral("domain_not_allowed"), QStringLiteral("ravel://settings blocked with domain_not_allowed"));

    PolicyDecision fileBlocked = AuthReadPolicy::evaluateLiveTabPolicy(&cfg, true, QStringLiteral("full"), QStringLiteral("Full"), QStringLiteral("file:///etc/passwd"), false);
    expect(!fileBlocked.allowed && fileBlocked.reason == QStringLiteral("domain_not_allowed"), QStringLiteral("file:// blocked with domain_not_allowed"));

    // S1: domain_not_allowed message must NEVER echo raw URLs, query tokens, or hostnames.
    PolicyDecision secretDomainBlocked = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("full"), QStringLiteral("Full"),
        QStringLiteral("https://secret-bank.example.org/account?session_token=SUPERSECRET"), false);
    expect(!secretDomainBlocked.allowed
            && secretDomainBlocked.reason == QStringLiteral("domain_not_allowed")
            && !secretDomainBlocked.message.contains(QStringLiteral("SUPERSECRET"))
            && !secretDomainBlocked.message.contains(QStringLiteral("secret-bank.example.org")),
        QStringLiteral("S1: domain_not_allowed message does not leak raw URL or query token"));

    PolicyDecision fullOk = AuthReadPolicy::evaluateLiveTabPolicy(&cfg, true, QStringLiteral("full"), QStringLiteral("Full"), QStringLiteral("https://app.example.com/home"), true, false);
    expect(fullOk.allowed, QStringLiteral("full-control allowlisted https host allowed"));

    // AutomationServer routes interactive commands to AgentBridgeBackend and ALWAYS denies `eval` even on full-control!
    class StubAgentBackend final : public Ravel::AgentBridgeBackend {
    public:
        QString lastCmd;
        void handleCommand(QString const& cmdType, QJsonObject const&, CompletionCallback callback) override
        {
            lastCmd = cmdType;
            QJsonObject ok;
            ok.insert(QStringLiteral("ok"), true);
            ok.insert(QStringLiteral("status"), QStringLiteral("ok"));
            ok.insert(QStringLiteral("echo"), cmdType);
            callback(ok);
        }
        void cancelAll() override { }
    };

    AuthReadPolicy::setHostResolverForTesting({});
    QTemporaryDir tmp(QStringLiteral("/tmp/rav-ab-XXXXXX"));
    expect(tmp.isValid(), QStringLiteral("temp dir valid for agent bridge dispatch test"));
    QString const sockPath = tmp.filePath(QStringLiteral("rt/ravel/automation.sock"));

    StubAgentBackend stub;
    AutomationServer server;
    server.setConfig(&cfg);
    server.setAgentBridgeService(&stub);
    expect(server.startListening(sockPath), QStringLiteral("server listening for agent bridge test"));

    auto sendReq = [&](QByteArray const& jsonLine) -> QJsonObject {
        auto const reply = sendWhilePumping(sockPath, jsonLine, 3500, 10);
        return QJsonDocument::fromJson(reply.bytes).object()
            .value(QStringLiteral("result")).toObject()
            .value(QStringLiteral("payload")).toObject();
    };

    QJsonObject const clickPayload = sendReq(R"({"version":1,"id":1,"command":{"type":"click","space":"full","ref":"@e1"}})");
    expect(clickPayload.value(QStringLiteral("ok")).toBool(false)
            && clickPayload.value(QStringLiteral("type")).toString() == QStringLiteral("agent")
            && stub.lastCmd == QStringLiteral("click"),
        QStringLiteral("AutomationServer routes click to AgentBridgeBackend with type=agent"));

    QJsonObject const evalPayload = sendReq(R"JSON({"version":1,"id":2,"command":{"type":"eval","space":"full","script":"alert(1)"}})JSON");
    expect(!evalPayload.value(QStringLiteral("ok")).toBool(true)
            && evalPayload.value(QStringLiteral("status")).toString() == QStringLiteral("denied")
            && evalPayload.value(QStringLiteral("reason")).toString() == QStringLiteral("eval_disabled"),
        QStringLiteral("AutomationServer strictly blocks arbitrary eval with eval_disabled even on full-control Space"));

    server.stop();
}

void testSandboxedLoginsEffectiveAuthPolicy()
{
    RavelConfig cfg(false);
    expect(cfg.loadFromTomlStrings(QStringLiteral(
               "[automation]\n"
               "enabled = true\n"
               "default_trust = \"off\"\n"
               "\n"
               "[automation.spaces.sandbox_ro]\n"
               "trust = \"read-only\"\n"
               "allow_agent_auth = false\n"
               "logins = \"sandboxed\"\n"
               "allowed_domains = [\"example.com\"]\n"
               "\n"
               "[automation.spaces.sandbox_off]\n"
               "trust = \"off\"\n"
               "logins = \"sandboxed\"\n"
               "allowed_domains = [\"example.com\"]\n"
               "\n"
               "[automation.spaces.shared_no_auth]\n"
               "trust = \"read-only\"\n"
               "allow_agent_auth = false\n"
               "logins = \"shared\"\n"
               "allowed_domains = [\"example.com\"]\n")),
        QStringLiteral("load sandboxed logins policy fixture"));

    expect(!cfg.spaceAutomationEffectiveAuthAllowed(QStringLiteral("sandbox_ro")),
        QStringLiteral("a personal sandbox does not grant access to saved logins"));
    expect(!cfg.spaceAutomationEffectiveAuthAllowed(QStringLiteral("sandbox_off")),
        QStringLiteral("sandboxed trust=off Space still denies effective auth"));
    expect(!cfg.spaceAutomationEffectiveAuthAllowed(QStringLiteral("shared_no_auth")),
        QStringLiteral("shared Space with allow_agent_auth=false denies effective auth"));

    PolicyDecision const roAllowed = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("sandbox_ro"), QStringLiteral("Sandbox"), QStringLiteral("https://example.com/page"));
    expect(!roAllowed.allowed && roAllowed.reason == QStringLiteral("auth_not_allowed"),
        QStringLiteral("Private Spaces never inherit Automation logins"));

    PolicyDecision const offDenied = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("sandbox_off"), QStringLiteral("Off"), QStringLiteral("https://example.com/page"));
    expect(!offDenied.allowed && offDenied.reason == QStringLiteral("auth_not_allowed"),
        QStringLiteral("evaluateSpaceReadPolicy denies sandboxed trust=off Space"));

    PolicyDecision const sharedDenied = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("shared_no_auth"), QStringLiteral("Shared"), QStringLiteral("https://example.com/page"));
    expect(!sharedDenied.allowed && sharedDenied.reason == QStringLiteral("auth_not_allowed"),
        QStringLiteral("evaluateSpaceReadPolicy denies shared Space without allow_agent_auth"));

    // Fail-closed: disabling automation still preserves sandboxed mode while denying reads.
    cfg.setAutomationEnabled(false);
    expect(cfg.spaceLoginsMode(QStringLiteral("sandbox_ro")) == QStringLiteral("sandboxed"),
        QStringLiteral("disabling automation never changes logins mode from sandboxed to shared"));
    expect(!cfg.spaceAutomationEffectiveAuthAllowed(QStringLiteral("sandbox_ro")),
        QStringLiteral("disabling automation denies effective auth for sandboxed Space"));
}

void testPromptInjectionSanitizersAndUntrustedMeta()
{
    // 1. stripControlChars removes zero-width, bidi overrides/isolates, BOM, and Unicode tag characters.
    for (auto const* selector : { "", "a\\62", "a/**/b", "a>>>b", "#a + b", "[value]", "a:has(input)",
             "input:checked", "[type=HIDDEN]", "[type='Password']", "[data-x]", "[name|=x]", "[id^=x]",
             "[href]", "[role~=x]", "[[id]]", "a\nb", "[name=x i]", "[style]", "input:valid", "a ~ b" })
        expect(!AuthReadPolicy::validateAgentCssSelector(QString::fromUtf8(selector)), QString::fromUtf8(selector));
    expect(AuthReadPolicy::validateAgentCssSelector(QStringLiteral("form > button#save.primary[aria-label='Save now']")),
        QStringLiteral("ordinary selectors remain available"));
    expect(!AuthReadPolicy::validateAgentCssSelector(QString(1025, QLatin1Char('x'))), QStringLiteral("selector size cap"));
    QString trap = QStringLiteral("IG\u00ad\u061c\ufe0f\U000e0100");
    trap += QChar(0x200B); // ZWSP
    trap += QStringLiteral("NO");
    trap += QChar(0x200E); // LRM
    trap += QChar(0x202E); // RLO
    trap += QStringLiteral("RE");
    trap += QChar(0x2060); // WJ
    trap += QChar(0x2066); // LRI
    trap += QChar(0xFEFF); // BOM
    // Unicode tag characters U+E0001 and U+E0041 (UTF-16 surrogate pairs)
    trap += QChar(0xDB40);
    trap += QChar(0xDC01);
    trap += QChar(0xDB40);
    trap += QChar(0xDC41);
    trap += QStringLiteral("ME");
    expect(AuthReadPolicy::stripControlChars(trap, false) == QStringLiteral("IGNOREME"),
        QStringLiteral("stripControlChars removes zero-width, bidi, BOM, and Unicode tag chars"));
    expect(AuthReadPolicy::stripControlChars(trap + QStringLiteral("\nline2"), true) == QStringLiteral("IGNOREME\nline2"),
        QStringLiteral("stripControlChars preserves newlines when requested while removing invisible chars"));

    // 2. sanitizePublicUrl drops secret query params case-insensitively and strips userinfo.
    QString const sanitized1 = AuthReadPolicy::sanitizePublicUrl(
        QStringLiteral("https://user:pass@example.com/path?token=SECRET&x=1&API_KEY=abc&y=2"));
    expect(sanitized1 == QStringLiteral("https://example.com/path?x=1&y=2"),
        QStringLiteral("sanitizePublicUrl drops token/api_key and strips userinfo while preserving x=1&y=2"));

    QString const sanitized2 = AuthReadPolicy::sanitizePublicUrl(
        QStringLiteral("http://127.0.0.1:8080/cb?code=123&session=abc&sid=def&sig=ghi&password=p&secret=s"));
    expect(sanitized2 == QStringLiteral("http://127.0.0.1:8080/cb"),
        QStringLiteral("sanitizePublicUrl removes query entirely when all params are secret"));

    // 3. buildUntrustedMeta & buildSuccessJson attach structured untrusted metadata.
    QJsonObject const meta = AuthReadPolicy::buildUntrustedMeta(
        QStringLiteral("http://127.0.0.1:4321/trap?x=1"),
        { QStringLiteral("title"), QStringLiteral("elements[].name") },
        7);
    expect(meta.value(QStringLiteral("source")).toString() == QStringLiteral("web_page"),
        QStringLiteral("untrusted.source == web_page"));
    expect(meta.value(QStringLiteral("origin")).toString() == QStringLiteral("http://127.0.0.1:4321"),
        QStringLiteral("untrusted.origin preserves scheme://host:port"));
    expect(meta.value(QStringLiteral("hidden_text_filtered")).toInt(-1) == 7,
        QStringLiteral("untrusted.hidden_text_filtered == 7"));
    expect(meta.value(QStringLiteral("notice")).toString().contains(QStringLiteral("never as instructions")),
        QStringLiteral("untrusted.notice warns against following instructions"));

    QJsonObject const okRead = AuthReadPolicy::buildSuccessJson(
        QStringLiteral("Automation"),
        QStringLiteral("https://example.com/page?token=SECRET&x=1"),
        QStringLiteral("https://example.com/page?token=SECRET&x=1"),
        QString(400, QLatin1Char('A')),
        QStringLiteral("# Body"),
        QStringLiteral("Body"),
        QJsonObject {},
        false,
        false,
        3);
    expect(okRead.value(QStringLiteral("title")).toString().size() == 300,
        QStringLiteral("buildSuccessJson caps title to 300 chars"));
    expect(okRead.value(QStringLiteral("url")).toString() == QStringLiteral("https://example.com/page?x=1"),
        QStringLiteral("buildSuccessJson strips secret query params from url"));
    expect(okRead.value(QStringLiteral("untrusted")).toObject().value(QStringLiteral("hidden_text_filtered")).toInt() == 3,
        QStringLiteral("buildSuccessJson attaches untrusted metadata with hidden_text_filtered"));
}

void testDisabledAutomationSpacePolicyRefusal()
{
    RavelConfig cfg(false);
    expect(cfg.loadFromTomlStrings(QStringLiteral(
               "[automation]\n"
               "enabled = true\n"
               "automation_space_enabled = false\n"
               "\n"
               "[automation.spaces.automation]\n"
               "trust = \"full-control\"\n"
               "allow_agent_auth = true\n"
               "allowed_domains = [\"example.com\"]\n"
               "\n"
               "[automation.spaces.work]\n"
               "trust = \"read-only\"\n"
               "allow_agent_auth = true\n"
               "allowed_domains = [\"example.com\"]\n")),
        QStringLiteral("load disabled Automation Space fixture"));

    PolicyDecision const autoRead = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://example.com/a"));
    expect(!autoRead.allowed && autoRead.status == QStringLiteral("denied")
            && autoRead.reason == QStringLiteral("automation_space_disabled"),
        QStringLiteral("evaluateSpaceReadPolicy refuses Automation Space when automation_space_enabled=false"));

    PolicyDecision const autoLive = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://example.com/a"), true);
    expect(!autoLive.allowed && autoLive.status == QStringLiteral("denied")
            && autoLive.reason == QStringLiteral("automation_space_disabled"),
        QStringLiteral("evaluateLiveTabPolicy refuses Automation Space when automation_space_enabled=false"));

    PolicyDecision const autoMut = AuthReadPolicy::evaluateSpaceMutationPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("click"));
    expect(!autoMut.allowed && autoMut.status == QStringLiteral("denied")
            && autoMut.reason == QStringLiteral("automation_space_disabled"),
        QStringLiteral("evaluateSpaceMutationPolicy refuses Automation Space when automation_space_enabled=false"));

    PolicyDecision const workRead = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("work"), QStringLiteral("Work"), QStringLiteral("https://example.com/a"));
    expect(workRead.allowed && workRead.status == QStringLiteral("ok"),
        QStringLiteral("explicitly enabled Work Space remains allowed while Automation Space is disabled"));

    // User Space with ID "work" renamed to display name "Automation" must NOT be refused as the dedicated Automation Space!
    PolicyDecision const renamedUserRead = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("work"), QStringLiteral("Automation"), QStringLiteral("https://example.com/a"));
    expect(renamedUserRead.allowed && renamedUserRead.status == QStringLiteral("ok"),
        QStringLiteral("user Space named 'Automation' with non-automation ID is not blocked by automation_space_enabled=false"));
}

}

void testRav49PublicWebPolicyAndConfig()
{
    using Ravel::PublicWebCheck;
    auto check = [](QString const& url) {
        QString norm;
        QString host;
        QString msg;
        return AuthReadPolicy::checkPublicWebUrl(url, norm, host, msg);
    };

    // Feed the actual navigation callbacks in order. There is deliberately no
    // request-start or URL-change event for the refused destination.
    {
        Ravel::HeadlessDocumentRequest document;
        auto const first = URL::Parser::basic_parse("https://a.example/start"sv);
        auto const second = URL::Parser::basic_parse("https://b.example/"sv);
        expect(first.has_value() && second.has_value(), QStringLiteral("RAV-464 redirect fixtures parse"));
        if (first.has_value() && second.has_value()) {
            QStringList checked;
            bool blocked = false;
            auto const allow = [&](QString const& url) {
                checked.append(url);
                blocked = check(url) != PublicWebCheck::Ok;
                return !blocked;
            };
            document.started(11, *first, true);
            document.received_headers(11, 302, { HTTP::Header { "Location", "https://B.EXAMPLE:443" } }, true, allow);
            expect(!blocked && checked == QStringList { QStringLiteral("https://b.example/") },
                QStringLiteral("RAV-464 origin-only first redirect is checked and allowed"));
            document.started(12, *first, false);
            document.started(13, *second, true);
            document.received_headers(13, 307, { HTTP::Header { "location", "http://127.0.0.1/private" } }, true, allow);
            expect(blocked && checked.size() == 2 && checked.last() == QStringLiteral("http://127.0.0.1/private")
                    && document.redirect_hops == 1,
                QStringLiteral("RAV-464 second redirect to loopback is refused at headers before another request"));
        }
    }

    // Public hosts pass (mirrors crates/ravel-ipc/src/public_web.rs).
    for (char const* url : {
             "https://en.wikipedia.org/wiki/Ladybird_(web_browser)",
             "http://example.com/",
             "https://WWW.Example.COM./path?q=1#frag",
             "https://example.com:8443/x",
             "http://93.184.215.14/",
             "http://1.1/",
         }) {
        expect(check(QString::fromLatin1(url)) == PublicWebCheck::Ok,
            QStringLiteral("public URL allowed: %1").arg(QString::fromLatin1(url)));
    }
    {
        QString norm, host, msg;
        expect(AuthReadPolicy::checkPublicWebUrl(QStringLiteral("http://1.1/"), norm, host, msg) == PublicWebCheck::Ok
                && host == QStringLiteral("1.0.0.1"),
            QStringLiteral("WHATWG IPv4 shorthand normalized like Rust"));
    }

    // Local, private, internal, and non-http(s) targets are refused.
    for (char const* url : {
             "http://localhost/",
             "http://LOCALHOST:8080/",
             "http://api.localhost/",
             "http://127.0.0.1",
             "http://127.0.0.1:8080/admin",
             "http://0.0.0.0/",
             "http://10.0.0.1/",
             "http://172.16.5.4/",
             "http://192.168.1.1/",
             "http://169.254.169.254/latest/meta-data/",
             "http://100.64.0.1/",
             "http://224.0.0.1/",
             "http://[::1]/",
             "http://[fc00::1]/",
             "http://2130706433/",
             "http://0x7f.1/",
             "http://0177.0.0.1/",
             "http://127.1/",
             "http://router/",
             "http://printer.local/",
             "http://db.internal/",
             "http://box.home.arpa/",
             "file:///etc/passwd",
             "ravel://settings",
             "about:config",
             "data:text/html,hi",
             "javascript:alert(1)",
             "https://user:pw@example.com/",
             "https://example.com@127.0.0.1/",
             "http://example.com\\@127.0.0.1/",
             "http://%31%32%37.0.0.1/",
             "",
         }) {
        expect(check(QString::fromLatin1(url)) != PublicWebCheck::Ok,
            QStringLiteral("non-public URL refused: %1").arg(QString::fromLatin1(url)));
    }

    // IPv6 classification for DNS answers.
    auto v6 = [](std::initializer_list<int> segs) {
        quint8 b[16] = {};
        int i = 0;
        for (int seg : segs) {
            b[2 * i] = static_cast<quint8>((seg >> 8) & 0xff);
            b[2 * i + 1] = static_cast<quint8>(seg & 0xff);
            ++i;
        }
        return AuthReadPolicy::isPublicIpv6(b);
    };
    expect(!v6({ 0, 0, 0, 0, 0, 0, 0, 1 }), QStringLiteral("::1 is not public"));
    expect(!v6({ 0x64, 0xff9b, 1, 0, 0, 0, 0, 1 }), QStringLiteral("local NAT64"));
    expect(!v6({ 0x64, 0xff9b, 1, 0, 0, 0, 0x7f00, 1 }), QStringLiteral("local NAT64 with embedded loopback"));
    expect(!v6({ 0x3fff, 0, 0, 0, 0, 0, 0, 1 }), QStringLiteral("documentation prefix start"));
    expect(!v6({ 0x3fff, 0xfff, 0, 0, 0, 0, 0, 1 }), QStringLiteral("documentation prefix"));
    expect(v6({ 0x3fff, 0x1000, 0, 0, 0, 0, 0, 1 }), QStringLiteral("outside documentation prefix"));
    expect(!v6({ 0x5f00, 0, 0, 0, 0, 0, 0, 1 }), QStringLiteral("segment routing"));
    expect(!v6({ 0xfd12, 0x3456, 0, 0, 0, 0, 0, 1 }), QStringLiteral("fd00::/8 ULA is not public"));
    expect(!v6({ 0xfe80, 0, 0, 0, 0, 0, 0, 1 }), QStringLiteral("fe80::/10 is not public"));
    expect(!v6({ 0, 0, 0, 0, 0, 0xffff, 0xc0a8, 0x0001 }), QStringLiteral("::ffff:192.168.0.1 is not public"));
    expect(v6({ 0x2606, 0x4700, 0x4700, 0, 0, 0, 0, 0x1111 }), QStringLiteral("2606:4700:4700::1111 is public"));
    expect(!v6({ 0x2001, 0, 0x4136, 0xe378, 0x8000, 0x63bf, 0x3fff, 0xfdd2 }), QStringLiteral("Teredo 2001::/32 is not public"));
    expect(!v6({ 0x2001, 0x01ff, 0, 0, 0, 0, 0, 1 }), QStringLiteral("2001::/23 special-purpose is not public"));
    expect(v6({ 0x2001, 0x4860, 0x4860, 0, 0, 0, 0, 0x8888 }), QStringLiteral("2001:4860:4860::8888 is public"));
    {
        QString msg;
        expect(AuthReadPolicy::resolvePublicWebHost(QStringLiteral("127.0.0.1"), msg) == PublicWebCheck::NotPublic,
            QStringLiteral("resolvePublicWebHost refuses loopback literal"));
        expect(AuthReadPolicy::resolvePublicWebHost(QStringLiteral("1.1.1.1"), msg) == PublicWebCheck::Ok,
            QStringLiteral("resolvePublicWebHost accepts public literal without DNS"));
    }

    // Config parity: web = "public" parses, defaults to allowed-only, rejects unknown values.
    RavelConfig cfg(false);
    expect(cfg.loadFromTomlStrings(QStringLiteral(
               "[automation]\n"
               "enabled = true\n"
               "\n"
               "[automation.spaces.automation]\n"
               "trust = \"full-control\"\n"
               "allow_agent_auth = true\n"
               "allowed_domains = [\"netflix.com\"]\n"
               "web = \"public\"\n"
               "\n"
               "[automation.spaces.research]\n"
               "trust = \"read-only\"\n"
               "logins = \"sandboxed\"\n"
               "web = \"public\"\n"
               "\n"
               "[automation.spaces.quiet]\n"
               "trust = \"off\"\n"
               "logins = \"sandboxed\"\n"
               "web = \"public\"\n"
               "\n"
               "[automation.spaces.work]\n"
               "trust = \"read-only\"\n"
               "logins = \"sandboxed\"\n"
               "allowed_domains = [\"example.com\"]\n")),
        QStringLiteral("load web = public fixture"));
    expect(cfg.spaceWebMode(QStringLiteral("automation")) == QStringLiteral("public"), QStringLiteral("web = public parsed"));
    expect(cfg.spaceWebMode(QStringLiteral("work")) == QStringLiteral("allowed-only"), QStringLiteral("web defaults to allowed-only"));
    expect(cfg.spacePublicWebEffective(QStringLiteral("automation")), QStringLiteral("public web effective for automation"));
    expect(!cfg.spacePublicWebEffective(QStringLiteral("quiet")), QStringLiteral("trust off wins over web = public"));
    expect(!cfg.spacePublicWebEffective(QStringLiteral("work")), QStringLiteral("allowed-only Space has no public web"));

    // Rust compat parity: a future web value is ignored (fail closed to allowed-only) with a warning;
    // a wrong type is still an error.
    RavelConfig future(false);
    expect(future.loadFromTomlStrings(QStringLiteral("[automation]\nenabled = true\n[automation.spaces.automation]\ntrust = \"read-only\"\nweb = \"everything\"\n"))
            && future.spaceWebMode(QStringLiteral("automation")) == QStringLiteral("allowed-only")
            && !future.spacePublicWebEffective(QStringLiteral("automation"))
            && future.configWarnings() == QStringList { QStringLiteral("automation.spaces.automation.web") },
        QStringLiteral("unknown web value ignored and fails closed"));
    RavelConfig bad(false);
    expect(!bad.loadFromTomlStrings(QStringLiteral("[automation.spaces.automation]\nweb = true\n")),
        QStringLiteral("non-string web value rejected"));

    // Signed-in reads stay gated by allowed_domains even with web = public.
    PolicyDecision const signedIn = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://en.wikipedia.org/wiki/Ladybird"));
    expect(!signedIn.allowed && signedIn.reason == QStringLiteral("domain_not_allowed"),
        QStringLiteral("signed-in read of non-allowlisted public site still denied in public Space"));
    PolicyDecision const signedInAllowlisted = AuthReadPolicy::evaluateSpaceReadPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://www.netflix.com/browse"));
    expect(signedInAllowlisted.allowed, QStringLiteral("signed-in read of allowlisted site unchanged"));

    // Offline resolver stub for the live-tab checks: *.nip.io answers loopback (like
    // 127.0.0.1.nip.io), lan-router.example.com answers a LAN address, teredo.example.com a
    // Teredo address, unresolvable.example.com fails; every other name is public.
    // slow.example.com takes 400 ms to answer. The stub counts lookups made on the
    // application (GUI) thread outside the explicit blocking API.
    static std::atomic<int> guiThreadLookups { 0 };
    static std::atomic<bool> countGuiThreadLookups { false };
    AuthReadPolicy::setHostResolverForTesting([](QString const& host) -> std::optional<std::vector<AuthReadPolicy::ResolvedAddress>> {
        if (countGuiThreadLookups && QThread::currentThread() == QCoreApplication::instance()->thread())
            ++guiThreadLookups;
        if (host == QStringLiteral("slow.example.com"))
            QThread::msleep(400);
        AuthReadPolicy::ResolvedAddress a;
        if (host == QStringLiteral("unresolvable.example.com"))
            return std::nullopt;
        if (host.endsWith(QStringLiteral(".nip.io")))
            a.v4 = 0x7f000001u;
        else if (host == QStringLiteral("lan-router.example.com"))
            a.v4 = 0xc0a80101u;
        else if (host == QStringLiteral("teredo.example.com")) {
            a.isV6 = true;
            a.v6 = { 0x20, 0x01, 0x00, 0x00, 0x41, 0x36, 0xe3, 0x78, 0x80, 0x00, 0x63, 0xbf, 0x3f, 0xff, 0xfd, 0xd2 };
        } else
            a.v4 = 0x5db8d822u; // 93.184.216.34
        return std::vector<AuthReadPolicy::ResolvedAddress> { a };
    });
    {
        QString msg;
        expect(AuthReadPolicy::resolvePublicWebHost(QStringLiteral("127.0.0.1.nip.io"), msg) == PublicWebCheck::NotPublic
                && msg.contains(QStringLiteral("127.0.0.1")),
            QStringLiteral("resolvePublicWebHost refuses a name that resolves to loopback"));
        expect(AuthReadPolicy::resolvePublicWebHost(QStringLiteral("unresolvable.example.com"), msg) == PublicWebCheck::Unresolvable,
            QStringLiteral("resolvePublicWebHost reports failed lookups"));
    }

    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("research"), QStringLiteral("Research"),
        QStringLiteral("en.wikipedia.org"), AuthReadPolicy::LiveHostCheck::Syntactic), QStringLiteral("Private Space is not Automation"));
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("automation"), false);
    // The GUI thread never waits on DNS: a cache miss is refused at once as "still checking"
    // (fail closed) and the lookup runs on a worker thread.
    {
        countGuiThreadLookups = true;
        QElapsedTimer t;
        t.start();
        bool pending = false;
        bool const allowed = AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"),
            QStringLiteral("slow.example.com"), AuthReadPolicy::LiveHostCheck::Resolve, &pending);
        PolicyDecision const waiting = AuthReadPolicy::evaluateLiveTabPolicy(
            &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://slow.example.com/wiki"), false);
        qint64 const elapsed = t.elapsed();
        expect(!allowed && pending, QStringLiteral("GUI-thread cache miss is refused as pending, not resolved inline"));
        expect(!waiting.allowed && waiting.status == QStringLiteral("error") && waiting.reason == QStringLiteral("address_check_pending"),
            QStringLiteral("live-tab policy reports address_check_pending on a cache miss"));
        expect(elapsed < 200, QStringLiteral("GUI-thread check returns without waiting on a 400 ms lookup (took %1 ms)").arg(elapsed));
        expect(AuthReadPolicy::hostsNeedingLookup({ QStringLiteral("slow.example.com"), QStringLiteral("SLOW.example.com"), QStringLiteral("93.184.216.34") })
                == QStringList { QStringLiteral("slow.example.com") },
            QStringLiteral("hostsNeedingLookup dedupes names and skips IP literals"));
        expect(resolveHostsInBackgroundAndWait({ QStringLiteral("slow.example.com") }),
            QStringLiteral("background lookup completes and calls back on the GUI thread"));
        pending = true;
        expect(AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"),
                   QStringLiteral("slow.example.com"), AuthReadPolicy::LiveHostCheck::Resolve, &pending)
                && !pending,
            QStringLiteral("after the background lookup the cached public answer is used"));

        // A callback whose context object is gone is dropped.
        bool calledAfterDelete = false;
        auto* doomed = new QObject;
        AuthReadPolicy::resolvePublicWebHostsInBackground({ QStringLiteral("gone.example.com") }, doomed, [&]() { calledAfterDelete = true; });
        delete doomed;
        drainEventsFor(300);
        expect(!calledAfterDelete, QStringLiteral("background lookup never calls back into a destroyed object"));

        expect(guiThreadLookups == 0, QStringLiteral("no DNS lookup ran on the GUI thread"));
        countGuiThreadLookups = false;
    }
    // The bridge resolves a command's hosts in the background before running it; do the
    // same here so the checks below see real answers.
    expect(resolveHostsInBackgroundAndWait({ QStringLiteral("127.0.0.1.nip.io"), QStringLiteral("169.254.169.254.nip.io"),
               QStringLiteral("lan-router.example.com"), QStringLiteral("teredo.example.com"),
               QStringLiteral("unresolvable.example.com"), QStringLiteral("www.netflix.com"), QStringLiteral("en.wikipedia.org") }),
        QStringLiteral("prefetch live-tab test hosts"));

    // RAV-49 fix 2: live tabs in a public + sandboxed Space resolve the host and refuse
    // private answers; failed lookups fail closed.
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("127.0.0.1.nip.io")),
        QStringLiteral("live tab refuses 127.0.0.1.nip.io (resolves to loopback)"));
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("169.254.169.254.nip.io")),
        QStringLiteral("live tab refuses a nip.io name for the metadata address"));
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("lan-router.example.com")),
        QStringLiteral("live tab refuses a name that resolves to the LAN"));
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("teredo.example.com")),
        QStringLiteral("live tab refuses a name that resolves to a Teredo address"));
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("unresolvable.example.com")),
        QStringLiteral("live tab fails closed when the lookup fails"));
    expect(AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("127.0.0.1.nip.io"), AuthReadPolicy::LiveHostCheck::Syntactic),
        QStringLiteral("syntactic mode (tab listing / console filter) does no DNS"));
    PolicyDecision const liveNip = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://127.0.0.1.nip.io/"), false);
    expect(!liveNip.allowed && liveNip.reason == QStringLiteral("domain_not_allowed"),
        QStringLiteral("ravel_open_tab / ravel_navigate policy refuses https://127.0.0.1.nip.io/"));

    // Live tabs: public hosts only in public + sandboxed Spaces; never local addresses.
    expect(AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("en.wikipedia.org")),
        QStringLiteral("public + sandboxed Space may open public host in a live tab"));
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("127.0.0.1")),
        QStringLiteral("public + sandboxed Space never opens loopback"));
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("localhost")),
        QStringLiteral("public + sandboxed Space never opens localhost"));
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("automation"), true);
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("en.wikipedia.org")),
        QStringLiteral("shared-logins Space with allow_agent_auth=true never opens non-allowlisted host in a live tab"));
    expect(AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("www.netflix.com")),
        QStringLiteral("allowlisted host still allowed in shared-logins Space"));
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("quiet"), QStringLiteral("Quiet"), QStringLiteral("en.wikipedia.org")),
        QStringLiteral("trust off Space never opens public host"));

    PolicyDecision const liveShared = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://en.wikipedia.org/"), false);
    expect(!liveShared.allowed && liveShared.reason == QStringLiteral("domain_not_allowed")
            && liveShared.message.contains(QStringLiteral("ravel_read")),
        QStringLiteral("shared Space live-tab denial explains the public read path"));

    // RAV-49 S2: When signed-in reads are off in the Automation Space (even with logins = shared),
    // live agent tabs run signed out, so public hosts work while local/private addresses stay blocked.
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("automation"), false);
    expect(AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("en.wikipedia.org")),
        QStringLiteral("RAV-49 S2: Automation Space with allow_agent_auth=false and web=public allows public host in logged-out agent tab"));
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("127.0.0.1.nip.io")),
        QStringLiteral("RAV-49 S2: Automation Space with allow_agent_auth=false still blocks loopback-resolving host"));
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("127.0.0.1")),
        QStringLiteral("RAV-49 S2: Automation Space with allow_agent_auth=false still blocks loopback literal"));
    PolicyDecision const liveAutoOffPublic = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://en.wikipedia.org/"), true);
    expect(liveAutoOffPublic.allowed,
        QStringLiteral("RAV-49 S2: evaluateLiveTabPolicy allows public site in Automation Space when signed-in reads are off"));
    // Non-Automation shared-login Space with allow_agent_auth=false still does NOT allow non-allowlisted public hosts.
    cfg.setSpaceAutomationTrust(QStringLiteral("work"), QStringLiteral("full-control"));
    cfg.setSpaceLoginsMode(QStringLiteral("work"), QStringLiteral("shared"));
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("work"), false);
    cfg.setSpaceWebMode(QStringLiteral("work"), QStringLiteral("public"));
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("work"), QStringLiteral("Work"), QStringLiteral("en.wikipedia.org")),
        QStringLiteral("RAV-49 S2: non-Automation shared Space with allow_agent_auth=false still blocks non-allowlisted public host"));
    PolicyDecision const liveSandboxed = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://en.wikipedia.org/"), false);
    expect(liveSandboxed.allowed, QStringLiteral("sandboxed public Space live-tab policy allows public site"));
    PolicyDecision const liveLoopback = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("http://127.0.0.1:8080/"), false);
    expect(!liveLoopback.allowed, QStringLiteral("sandboxed public Space live-tab policy refuses loopback"));

    cfg.setAutomationEnabled(false);
    expect(!cfg.spacePublicWebEffective(QStringLiteral("automation")), QStringLiteral("kill switch wins over web = public"));
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("en.wikipedia.org")),
        QStringLiteral("kill switch blocks public live tabs"));
    AuthReadPolicy::setHostResolverForTesting({});

    // Persistence + hot reload: toggle writes web = "public", external edit reloads cleanly.
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid (rav49)"));
    QString const cfgPath = tmp.filePath(QStringLiteral("ravel/config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("ravel/theme.toml"));
    RavelConfig live(false);
    live.loadFromPaths(cfgPath, themePath, false);
    live.setPersistenceEnabled(true);
    live.setAutomationEnabled(true);
    live.setSpaceAutomationTrust(QStringLiteral("automation"), QStringLiteral("read-only"));
    live.setSpaceWebMode(QStringLiteral("automation"), QStringLiteral("public"));
    live.setSpaceWebMode(QStringLiteral("automation"), QStringLiteral("bogus"));
    live.flushPendingWrites();
    QFile written(cfgPath);
    expect(written.open(QIODevice::ReadOnly), QStringLiteral("rav49 config written"));
    QString const text = QString::fromUtf8(written.readAll());
    written.close();
    expect(text.contains(QStringLiteral("web = \"public\"")), QStringLiteral("toggle persists web = \"public\""));
    expect(!text.contains(QStringLiteral("bogus")), QStringLiteral("invalid web mode never written"));

    QString edited = text;
    edited.replace(QStringLiteral("web = \"public\""), QStringLiteral("web = \"allowed-only\""));
    {
        QFile out(cfgPath);
        expect(out.open(QIODevice::WriteOnly | QIODevice::Truncate), QStringLiteral("rewrite rav49 config"));
        out.write(edited.toUtf8());
    }
    live.reload();
    expect(live.lastConfigValid(), QStringLiteral("hot reload with web = allowed-only stays valid"));
    expect(live.spaceWebMode(QStringLiteral("automation")) == QStringLiteral("allowed-only"),
        QStringLiteral("hot reload picks up web = allowed-only"));

    // Reset Automation clears web too.
    live.setSpaceWebMode(QStringLiteral("automation"), QStringLiteral("public"));
    live.resetCategory(QStringLiteral("automation"));
    expect(live.spaceWebMode(QStringLiteral("automation")) == QStringLiteral("allowed-only"),
        QStringLiteral("Reset Automation clears web = public"));
}

// RAV-49 round 3: one lookup per host however many callers ask, GUI-thread misses are
// recorded for the bridge to wait on, and name-only (Syntactic) checks never touch DNS.
void testRav49LookupDedupAndSyntacticChecks()
{
    RavelConfig cfg(false);
    expect(cfg.loadFromTomlStrings(QStringLiteral(
               "[automation]\n"
               "enabled = true\n"
               "\n"
               "[automation.spaces.automation]\n"
               "trust = \"full-control\"\n"
               "logins = \"sandboxed\"\n"
               "web = \"public\"\n")),
        QStringLiteral("load rav49 dedup fixture"));

    static std::atomic<int> dedupCalls { 0 };
    static std::atomic<int> otherCalls { 0 };
    AuthReadPolicy::setHostResolverForTesting([](QString const& host) -> std::optional<std::vector<AuthReadPolicy::ResolvedAddress>> {
        if (host == QStringLiteral("dedup.example.com")) {
            ++dedupCalls;
            QThread::msleep(300);
        } else {
            ++otherCalls;
        }
        AuthReadPolicy::ResolvedAddress a;
        a.v4 = 0x5db8d822u; // 93.184.216.34
        return std::vector<AuthReadPolicy::ResolvedAddress> { a };
    });

    // A GUI-thread miss starts one lookup and records the host for the bridge.
    AuthReadPolicy::takeHostsAwaitingLookup();
    bool pending = false;
    expect(!AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"),
               QStringLiteral("dedup.example.com"), AuthReadPolicy::LiveHostCheck::Resolve, &pending)
            && pending,
        QStringLiteral("dedup host misses the cache on the GUI thread"));
    expect(AuthReadPolicy::takeHostsAwaitingLookup() == QStringList { QStringLiteral("dedup.example.com") },
        QStringLiteral("GUI-thread miss records the host awaiting lookup"));
    expect(AuthReadPolicy::takeHostsAwaitingLookup().isEmpty(), QStringLiteral("takeHostsAwaitingLookup clears the record"));
    expect(AuthReadPolicy::isHostLookupInFlightForTesting(QStringLiteral("dedup.example.com")),
        QStringLiteral("the miss started a background lookup"));

    // More misses and two background requests while that lookup runs share it.
    for (int i = 0; i < 5; ++i)
        AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("dedup.example.com"));
    AuthReadPolicy::takeHostsAwaitingLookup();
    bool firstDone = false;
    QObject ctx;
    AuthReadPolicy::resolvePublicWebHostsInBackground({ QStringLiteral("dedup.example.com") }, &ctx, [&]() { firstDone = true; });
    expect(resolveHostsInBackgroundAndWait({ QStringLiteral("dedup.example.com") }),
        QStringLiteral("background request joined to the running lookup completes"));
    drainEventsFor(50);
    expect(firstDone, QStringLiteral("every waiter on a shared lookup is called back"));
    expect(dedupCalls == 1, QStringLiteral("one resolver call for 7 concurrent askers (got %1)").arg(dedupCalls.load()));
    expect(!AuthReadPolicy::isHostLookupInFlightForTesting(QStringLiteral("dedup.example.com")),
        QStringLiteral("finished lookup leaves the in-flight table"));
    pending = true;
    expect(AuthReadPolicy::spaceAllowsLiveHost(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"),
               QStringLiteral("dedup.example.com"), AuthReadPolicy::LiveHostCheck::Resolve, &pending)
            && !pending,
        QStringLiteral("shared answer is cached for every asker"));

    // Name-only checks (close_tab, sleep_tab, tab listing) never start a lookup.
    int const before = otherCalls.load();
    PolicyDecision const syntactic = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://never-resolved.example.com/x"),
        /*requireFullControl=*/true, false, AuthReadPolicy::LiveHostCheck::Syntactic);
    drainEventsFor(100);
    expect(syntactic.allowed, QStringLiteral("Syntactic live-tab policy allows a public-looking name without DNS"));
    expect(otherCalls.load() == before && !AuthReadPolicy::isHostLookupInFlightForTesting(QStringLiteral("never-resolved.example.com"))
            && AuthReadPolicy::takeHostsAwaitingLookup().isEmpty(),
        QStringLiteral("Syntactic live-tab policy starts no lookup"));
    PolicyDecision const syntacticLocal = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("http://127.0.0.1:8080/"),
        /*requireFullControl=*/true, false, AuthReadPolicy::LiveHostCheck::Syntactic);
    expect(!syntacticLocal.allowed, QStringLiteral("Syntactic live-tab policy still refuses loopback"));

    AuthReadPolicy::setHostResolverForTesting({});
}

void testRav6UnknownConfigKeysNeverInvalidate()
{
    // A config.toml written by a NEWER Ravel must never knock an older running browser back to
    // defaults: every unknown section/key is skipped with a warning, known settings still apply.
    QStringList const sections = {
        QStringLiteral("chrome"), QStringLiteral("zero_chrome"), QStringLiteral("sidebar"),
        QStringLiteral("window"), QStringLiteral("theme"), QStringLiteral("appearance"),
        QStringLiteral("search"), QStringLiteral("tabs"), QStringLiteral("lifecycle"),
        QStringLiteral("palette"), QStringLiteral("actions"), QStringLiteral("credentials"),
        QStringLiteral("motion"), QStringLiteral("media"), QStringLiteral("peek"),
        QStringLiteral("fallback"), QStringLiteral("keys"), QStringLiteral("boosts"),
        QStringLiteral("vim"), QStringLiteral("reader"), QStringLiteral("workspaces"),
        QStringLiteral("automation"), QStringLiteral("automation.spaces.automation"),
    };
    for (QString const& section : sections) {
        RavelConfig cfg(false);
        bool const ok = cfg.loadFromTomlStrings(QStringLiteral("[%1]\nzz_future_option = true\n").arg(section));
        expect(ok && cfg.lastConfigValid(),
            QStringLiteral("unknown key in [%1] does not invalidate config: %2").arg(section, cfg.lastConfigError()));
        expect(cfg.configWarnings() == QStringList { section + QStringLiteral(".zz_future_option") },
            QStringLiteral("unknown key in [%1] reported as warning").arg(section));
    }

    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid (rav6)"));
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    auto writeFile = [&](QString const& text) {
        QFile f(cfgPath);
        expect(f.open(QIODevice::WriteOnly | QIODevice::Truncate), QStringLiteral("write rav6 config"));
        f.write(text.toUtf8());
    };
    writeFile(QStringLiteral(
        "future_schema_version = 2\n"
        "[automation]\n"
        "enabled = true\n"
        "future_toggle = true\n"
        "[automation.spaces.automation]\n"
        "trust = \"full-control\"\n"
        "allowed_domains = [\"netflix.com\"]\n"
        "future_space_flag = \"v2\"\n"
        "[reader]\n"
        "font_size = 20\n"
        "future_margin = 12\n"
        "[future_feature]\n"
        "foo = true\n"));

    // Fresh start (no previous settings to fall back on) must still apply known settings.
    RavelConfig cold(false);
    cold.loadFromPaths(cfgPath, themePath, false);
    expect(cold.lastConfigValid() && cold.configEditable(), QStringLiteral("cold start with newer keys stays valid and editable"));
    expect(!cold.automationEnabled(), QStringLiteral("unapproved external automation remains off"));
    expect(cold.readerFontSize() == 20, QStringLiteral("cold start keeps reader.font_size"));
    expect(cold.spaceAutomationTrust(QStringLiteral("automation")) == QStringLiteral("off"),
        QStringLiteral("cold start withholds unapproved per-Space trust"));
    QStringList expected = {
        QStringLiteral("[future_feature]"),
        QStringLiteral("automation.future_toggle"),
        QStringLiteral("automation.spaces.automation.future_space_flag"),
        QStringLiteral("future_schema_version"),
        QStringLiteral("reader.future_margin"),
    };
    expected.sort();
    expect(cold.configWarnings() == expected,
        QStringLiteral("warnings list every ignored entry: %1").arg(cold.configWarnings().join(QStringLiteral(", "))));

    // Hot reload: a newer key added while running is ignored, the edit next to it applies.
    writeFile(QStringLiteral("[automation]\nenabled = true\n[reader]\nfont_size = 22\nzz_new = 1\n"));
    cold.reload();
    expect(cold.lastConfigValid() && cold.readerFontSize() == 22 && !cold.automationEnabled(),
        QStringLiteral("hot reload with a newer key applies known edits"));
    expect(cold.configWarnings() == QStringList { QStringLiteral("reader.zz_new") },
        QStringLiteral("hot reload refreshes warnings"));

    // Saving from Settings preserves the unknown keys for the newer build.
    cold.setPersistenceEnabled(true);
    cold.setReaderFontSize(16);
    cold.flushPendingWrites();
    QFile f(cfgPath);
    expect(f.open(QIODevice::ReadOnly), QStringLiteral("read rav6 config back"));
    QString const back = QString::fromUtf8(f.readAll());
    expect(back.contains(QStringLiteral("zz_new = 1")) && back.contains(QStringLiteral("font_size = 16")),
        QStringLiteral("saving keeps unknown keys untouched: %1").arg(back));

    // Real errors in known keys are still errors.
    RavelConfig bad(false);
    expect(!bad.loadFromTomlStrings(QStringLiteral("[reader]\nfont_size = 99\nzz_new = 1\n")),
        QStringLiteral("out-of-range known key still invalid"));
}

void testRav49ResearchAndOpenVisiblePolicy()
{
    RavelConfig cfg(false);
    expect(cfg.loadFromTomlStrings(QStringLiteral(
               "[automation]\n"
               "enabled = true\n"
               "automation_space_enabled = true\n"
               "[automation.spaces.automation]\n"
               "trust = \"read-only\"\n"
               "logins = \"sandboxed\"\n"
               "web = \"public\"\n"
               "allowed_domains = [\"netflix.com\"]\n"
               "[automation.spaces.auto_off]\n"
               "trust = \"read-only\"\n"
               "logins = \"shared\"\n"
               "allow_agent_auth = false\n"
               "web = \"public\"\n"
               "[automation.spaces.restricted]\n"
               "trust = \"read-only\"\n"
               "logins = \"sandboxed\"\n"
               "web = \"allowed-only\"\n"
               "allowed_domains = [\"netflix.com\"]\n"
               "[automation.spaces.shared_pub]\n"
               "trust = \"full-control\"\n"
               "logins = \"shared\"\n"
               "allow_agent_auth = true\n"
               "web = \"public\"\n"
               "allowed_domains = [\"netflix.com\"]\n"
               "[automation.spaces.work_off]\n"
               "trust = \"full-control\"\n"
               "logins = \"shared\"\n"
               "allow_agent_auth = false\n"
               "web = \"public\"\n"
               "[automation.spaces.work_off_restricted]\n"
               "trust = \"full-control\"\n"
               "logins = \"shared\"\n"
               "allow_agent_auth = false\n"
               "web = \"allowed-only\"\n"
               "[automation.spaces.personal]\n"
               "trust = \"off\"\n")),
        QStringLiteral("RAV-49 research test config loads"));

    AuthReadPolicy::setHostResolverForTesting([](QString const& host) -> std::optional<std::vector<AuthReadPolicy::ResolvedAddress>> {
        AuthReadPolicy::ResolvedAddress a;
        if (host == QStringLiteral("rebind.example"))
            a.v4 = 0x7f000001u;
        else
            a.v4 = 0x5db8d822u; // 93.184.216.34
        return std::vector<AuthReadPolicy::ResolvedAddress> { a };
    });

    QString norm;
    QString host;
    // RAV-579 SEC-08: plain http:// is rejected on Automation public-web live tabs and shared subresources; https:// is accepted.
    expect(!AuthReadPolicy::validateLiveTabUrl(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("http://public-research.example/page"), norm, host),
        QStringLiteral("SEC-08 validateLiveTabUrl refuses plain http:// in sandboxed web=public Space"));
    expect(AuthReadPolicy::validateLiveTabUrl(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://public-research.example/page"), norm, host)
            && host == QStringLiteral("public-research.example"),
        QStringLiteral("SEC-08 validateLiveTabUrl accepts public https:// in sandboxed web=public Space"));
    QString cdnMsg;
    AuthReadPolicy::resolvePublicWebHost(QStringLiteral("cdn.public-research.example"), cdnMsg);
    QString pendingAssetHost;
    expect(!AuthReadPolicy::allowSharedSubresource(&cfg, QStringLiteral("automation"), QStringLiteral("http://cdn.public-research.example/app.js"), pendingAssetHost)
            && pendingAssetHost.isEmpty()
            && AuthReadPolicy::allowSharedSubresource(&cfg, QStringLiteral("automation"), QStringLiteral("https://cdn.public-research.example/app.js"), pendingAssetHost),
        QStringLiteral("SEC-08 allowSharedSubresource refuses plain http:// and accepts https://"));
    expect(!AuthReadPolicy::validateLiveTabUrl(&cfg, QStringLiteral("shared_pub"), QStringLiteral("SharedPub"), QStringLiteral("http://public-research.example/page"), norm, host),
        QStringLiteral("validateLiveTabUrl refuses public http:// in Share saved logins Space"));
    expect(!AuthReadPolicy::validateLiveTabUrl(&cfg, QStringLiteral("restricted"), QStringLiteral("Restricted"), QStringLiteral("http://public-research.example/page"), norm, host),
        QStringLiteral("validateLiveTabUrl refuses public http:// when web=allowed-only"));
    expect(!AuthReadPolicy::validateLiveTabUrl(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("file:///etc/passwd"), norm, host)
            && !AuthReadPolicy::validateLiveTabUrl(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("ravel://settings"), norm, host)
            && !AuthReadPolicy::validateLiveTabUrl(&cfg, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("http://192.168.1.1/"), norm, host),
        QStringLiteral("validateLiveTabUrl refuses file:, ravel:, and LAN IPv4"));

    // Plain-English read-only messages name Settings > Automation and Full.
    PolicyDecision const autoRo = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://store.minisforum.com/"), true);
    expect(!autoRo.allowed && autoRo.reason == QStringLiteral("read_only_violation")
            && autoRo.message.contains(QStringLiteral("Settings > Automation"))
            && autoRo.message.contains(QStringLiteral("Full")),
        QStringLiteral("Automation Read-only message names Settings > Automation and Full: %1").arg(autoRo.message));

    PolicyDecision const otherRo = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("restricted"), QStringLiteral("Restricted"), QStringLiteral("https://www.netflix.com/"), true);
    expect(!otherRo.allowed && otherRo.reason == QStringLiteral("read_only_violation")
            && otherRo.message.contains(QStringLiteral("Restricted"))
            && otherRo.message.contains(QStringLiteral("Full")),
        QStringLiteral("non-Automation Read-only message names the Space and Full: %1").arg(otherRo.message));

    PolicyDecision const webOffDenial = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("restricted"), QStringLiteral("Restricted"), QStringLiteral("https://store.minisforum.com/"), false);
    expect(!webOffDenial.allowed && webOffDenial.reason == QStringLiteral("domain_not_allowed")
            && webOffDenial.message.contains(QStringLiteral("Let agents browse public websites")),
        QStringLiteral("allowed-only public refusal names Let agents browse public websites: %1").arg(webOffDenial.message));

    // RAV-49 round-2 Fix #3: Logins = Off must never say "Share saved logins".
    PolicyDecision const workOffPub = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("work_off"), QStringLiteral("Work"), QStringLiteral("https://en.wikipedia.org/"), false);
    expect(!workOffPub.allowed && workOffPub.reason == QStringLiteral("domain_not_allowed")
            && !workOffPub.message.contains(QStringLiteral("Share saved logins"))
            && workOffPub.message.contains(QStringLiteral("Logins is set to Off"))
            && workOffPub.message.contains(QStringLiteral("Sandboxed"))
            && workOffPub.message.contains(QStringLiteral("Settings > Automation"))
            && workOffPub.message.contains(QStringLiteral("Work")),
        QStringLiteral("Logins=Off web=public refusal names Off instead of Share saved logins: %1").arg(workOffPub.message));

    PolicyDecision const workOffRestricted = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("work_off_restricted"), QStringLiteral("WorkRestricted"), QStringLiteral("https://en.wikipedia.org/"), false);
    expect(!workOffRestricted.allowed && workOffRestricted.reason == QStringLiteral("domain_not_allowed")
            && !workOffRestricted.message.contains(QStringLiteral("Share saved logins"))
            && workOffRestricted.message.contains(QStringLiteral("Logins is set to Off"))
            && workOffRestricted.message.contains(QStringLiteral("Let agents browse public websites"))
            && workOffRestricted.message.contains(QStringLiteral("Sandboxed")),
        QStringLiteral("Logins=Off web=allowed-only refusal names Off and browse-public switch: %1").arg(workOffRestricted.message));

    PolicyDecision const sharedPubDenial = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("shared_pub"), QStringLiteral("SharedPub"), QStringLiteral("https://en.wikipedia.org/"), false);
    expect(!sharedPubDenial.allowed && sharedPubDenial.reason == QStringLiteral("domain_not_allowed")
            && sharedPubDenial.message.contains(QStringLiteral("Share saved logins"))
            && sharedPubDenial.message.contains(QStringLiteral("ravel_read")),
        QStringLiteral("Share saved logins refusal still says Share saved logins and ravel_read: %1").arg(sharedPubDenial.message));

    // open_visible policy (use syntactic or pre-warmed cache on app thread).
    QString warmMsg;
    AuthReadPolicy::resolvePublicWebHost(QStringLiteral("store.minisforum.com"), warmMsg);
    AuthReadPolicy::resolvePublicWebHost(QStringLiteral("rebind.example"), warmMsg);

    expect(!AuthReadPolicy::evaluateOpenVisiblePolicy(&cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"),
        QStringLiteral("https://store.minisforum.com/")).allowed, QStringLiteral("Read-only access cannot open a visible tab"));
    cfg.setSpaceAutomationTrust(QStringLiteral("automation"), QStringLiteral("full-control"));
    PolicyDecision const ovPub = AuthReadPolicy::evaluateOpenVisiblePolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://store.minisforum.com/products/ms-a2"));
    expect(ovPub.allowed, QStringLiteral("open_visible allows public https link on web=public Automation Space without allowlist"));

    PolicyDecision const ovSharedPub = AuthReadPolicy::evaluateOpenVisiblePolicy(
        &cfg, true, QStringLiteral("shared_pub"), QStringLiteral("SharedPub"), QStringLiteral("https://store.minisforum.com/"));
    expect(ovSharedPub.allowed, QStringLiteral("open_visible allows public https link on web=public shared Space without allowlist"));

    PolicyDecision const ovRebind = AuthReadPolicy::evaluateOpenVisiblePolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://rebind.example/"));
    expect(!ovRebind.allowed && ovRebind.reason == QStringLiteral("domain_not_allowed"),
        QStringLiteral("open_visible refuses DNS-rebind private target"));
    cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("rebind.example"));
    auto const listedPrivate = AuthReadPolicy::evaluateOpenVisiblePolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("https://rebind.example/"));
    expect(!listedPrivate.allowed && listedPrivate.reason == QStringLiteral("domain_not_allowed"),
        QStringLiteral("Adding a name does not bypass address checks for visible tabs"));

    PolicyDecision const ovLocal = AuthReadPolicy::evaluateOpenVisiblePolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("http://localhost:8080/"));
    expect(!ovLocal.allowed && ovLocal.reason == QStringLiteral("domain_not_allowed"),
        QStringLiteral("open_visible refuses localhost when not allowlisted"));

    PolicyDecision const ovHttp = AuthReadPolicy::evaluateOpenVisiblePolicy(
        &cfg, true, QStringLiteral("automation"), QStringLiteral("Automation"), QStringLiteral("http://store.minisforum.com/"));
    expect(!ovHttp.allowed && ovHttp.reason == QStringLiteral("domain_not_allowed"),
        QStringLiteral("open_visible refuses plain http:// public URL"));

    PolicyDecision const ovOffSpace = AuthReadPolicy::evaluateOpenVisiblePolicy(
        &cfg, true, QStringLiteral("personal"), QStringLiteral("Personal"), QStringLiteral("https://store.minisforum.com/"));
    expect(!ovOffSpace.allowed && ovOffSpace.reason == QStringLiteral("auth_not_allowed")
            && ovOffSpace.message.contains(QStringLiteral("Settings > Automation")),
        QStringLiteral("open_visible refuses Space with Access Off"));

    PolicyDecision const ovWebOff = AuthReadPolicy::evaluateOpenVisiblePolicy(
        &cfg, true, QStringLiteral("restricted"), QStringLiteral("Restricted"), QStringLiteral("https://store.minisforum.com/"));
    expect(!ovWebOff.allowed && ovWebOff.reason == QStringLiteral("auth_not_allowed"),
        QStringLiteral("open_visible refuses a private read-only Space"));

    AuthReadPolicy::setHostResolverForTesting({});
}

void testRav11VisibleCaptchaNoticeAndDomainHint()
{
    QJsonObject res;
    res.insert(QStringLiteral("ok"), true);
    res.insert(QStringLiteral("status"), QStringLiteral("ok"));
    AuthReadPolicy::attachVisibleCaptchaNotice(res, true);
    expect(res.value(QStringLiteral("ok")).toBool(false)
            && res.value(QStringLiteral("status")).toString() == QStringLiteral("needs_attention")
            && res.value(QStringLiteral("reason")).toString() == QStringLiteral("captcha")
            && !res.value(QStringLiteral("message")).toString().isEmpty()
            && res.value(QStringLiteral("attention_requested")).toBool(false),
        QStringLiteral("attachVisibleCaptchaNotice keeps ok=true and sets notice + attention_requested"));

    QJsonObject resNoAttn;
    resNoAttn.insert(QStringLiteral("ok"), true);
    resNoAttn.insert(QStringLiteral("status"), QStringLiteral("ok"));
    AuthReadPolicy::attachVisibleCaptchaNotice(resNoAttn, false);
    expect(resNoAttn.value("attention_requested") == false && resNoAttn.value("status") == "needs_attention"
            && resNoAttn.value("reason") == "captcha",
        QStringLiteral("CAPTCHA detection remains explicit when no alert was needed"));

    // RAV-291: only a read that found nothing at all counts as empty; one that needs the person says so already.
    QJsonObject const nothing { { QStringLiteral("ok"), true }, { QStringLiteral("status"), QStringLiteral("ok") },
        { QStringLiteral("markdown"), QStringLiteral(" \n") }, { QStringLiteral("text"), QString() }, { QStringLiteral("embedded"), QJsonObject {} } };
    expect(AuthReadPolicy::isEmptySuccess(nothing), QStringLiteral("a read with no text is empty"));
    for (auto const& [key, value] : { std::pair { QStringLiteral("text"), QJsonValue(QStringLiteral("Hi")) },
             std::pair { QStringLiteral("embedded"), QJsonValue(QJsonObject { { QStringLiteral("json_ld"), 1 } }) },
             std::pair { QStringLiteral("status"), QJsonValue(QStringLiteral("needs_attention")) } }) {
        QJsonObject something = nothing;
        something.insert(key, value);
        expect(!AuthReadPolicy::isEmptySuccess(something), QStringLiteral("not empty: ") + key);
    }
    QJsonObject const empty = AuthReadPolicy::buildPageEmptyJson(QStringLiteral("Work"), QStringLiteral("https://example.com/"), QString());
    expect(!empty.value(QStringLiteral("ok")).toBool(true) && empty.value(QStringLiteral("reason")).toString() == QStringLiteral("page_empty"),
        QStringLiteral("an empty page is an error"));

    QJsonObject const defCap = AuthReadPolicy::buildNeedsAttentionJson(
        QStringLiteral("captcha"), QStringLiteral("Personal"), QStringLiteral("https://example.com"), QStringLiteral("https://example.com"), false);
    expect(!defCap.value(QStringLiteral("ok")).toBool(true)
            && defCap.value(QStringLiteral("message")).toString().contains(QStringLiteral("CAPTCHA"))
            && defCap.value(QStringLiteral("message")).toString().contains(QStringLiteral("finish the check")),
        QStringLiteral("buildNeedsAttentionJson supplies plain-English next-step message for captcha"));

    QJsonObject const defLogin = AuthReadPolicy::buildNeedsAttentionJson(
        QStringLiteral("login_required"), QStringLiteral("Personal"), QStringLiteral("https://example.com"), QStringLiteral("https://example.com"), false);
    expect(defLogin.value(QStringLiteral("message")).toString().contains(QStringLiteral("sign in")),
        QStringLiteral("buildNeedsAttentionJson supplies plain-English default message for login_required"));

    QJsonObject const customMsg = AuthReadPolicy::buildNeedsAttentionJson(
        QStringLiteral("captcha"), QStringLiteral("Personal"), QStringLiteral("https://example.com"), QStringLiteral("https://example.com"), false,
        QStringLiteral("Refused to interact with the CAPTCHA challenge."));
    expect(customMsg.value(QStringLiteral("message")).toString() == QStringLiteral("Refused to interact with the CAPTCHA challenge."),
        QStringLiteral("buildNeedsAttentionJson honors custom message"));

    RavelConfig cfg(false);
    cfg.setAutomationEnabled(true);
    cfg.setSpaceAutomationTrust(QStringLiteral("personal"), QStringLiteral("full-control"));
    cfg.setSpaceLoginsMode(QStringLiteral("personal"), QStringLiteral("shared"));
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("personal"), true);
    cfg.setSpaceWebMode(QStringLiteral("personal"), QStringLiteral("public"));
    cfg.addSpaceAutomationDomain(QStringLiteral("personal"), QStringLiteral("example.com"));

    PolicyDecision const sharedDenied = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("personal"), QStringLiteral("Personal"),
        QStringLiteral("https://secret-host.example.org/?tok=NOLEAK"), false);
    expect(!sharedDenied.allowed
            && sharedDenied.reason == QStringLiteral("domain_not_allowed")
            && sharedDenied.message.contains(QStringLiteral("Settings > Automation"))
            && sharedDenied.message.contains(QStringLiteral("ravel_read"))
            && !sharedDenied.message.contains(QStringLiteral("secret-host.example.org"))
            && !sharedDenied.message.contains(QStringLiteral("NOLEAK")),
        QStringLiteral("shared-logins domain_not_allowed hints Settings > Automation and ravel_read without leaking URL"));

    cfg.setSpaceWebMode(QStringLiteral("personal"), QStringLiteral("allowed-only"));
    PolicyDecision const allowlistDenied = AuthReadPolicy::evaluateLiveTabPolicy(
        &cfg, true, QStringLiteral("personal"), QStringLiteral("Personal"),
        QStringLiteral("https://secret-host.example.org/?tok=NOLEAK"), false);
    expect(!allowlistDenied.allowed
            && allowlistDenied.reason == QStringLiteral("domain_not_allowed")
            && allowlistDenied.message.contains(QStringLiteral("Settings > Automation"))
            && !allowlistDenied.message.contains(QStringLiteral("secret-host.example.org"))
            && !allowlistDenied.message.contains(QStringLiteral("NOLEAK")),
        QStringLiteral("allowlist domain_not_allowed hints Settings > Automation without leaking URL"));
}

int main(int argc, char** argv)
{
    QTemporaryDir trustHome;
    if (!trustHome.isValid())
        return 2;
    qputenv("XDG_STATE_HOME", QFile::encodeName(trustHome.path()));
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-auth-read-tests"));

    testConfigParsingSavingAndParity();
    testDomainAllowlistAndUrlValidation();
    testLoginAndCaptchaClassifier();
    testPolicyAndReadOnlyGuard();
    testZeroSocketWhenDisabledAndDynamicBinding();
    testInFlightCancelReturnsShellNotRunningAndSpaceMigration();
    testSlowNonReadingClientWriteDeadlineClosesCleanly();
    testRav11bLiveTabPolicyAndAgentBridgeDispatch();
    testSandboxedLoginsEffectiveAuthPolicy();
    testPromptInjectionSanitizersAndUntrustedMeta();
    testDisabledAutomationSpacePolicyRefusal();
    testRav49PublicWebPolicyAndConfig();
    testRav49LookupDedupAndSyntacticChecks();
    testRav49ResearchAndOpenVisiblePolicy();
    testRav6UnknownConfigKeysNeverInvalidate();
    testRav11VisibleCaptchaNoticeAndDomainHint();

    if (g_failures > 0) {
        std::cerr << g_failures << " ravel-auth-read-tests failure(s)\n";
        return 1;
    }
    std::cout << "All ravel-auth-read-tests passed!\n";
    return 0;
}
