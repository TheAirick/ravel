#include "actions/ContextActionParser.h"
#include "actions/ContextActionsManager.h"
#include "boosts/BoostsManager.h"
#include "config/ChromeResolver.h"
#include "config/FallbackLauncher.h"
#include "config/HostEnvironment.h"
#include "config/LocalTrustStore.h"
#include "config/RavelConfig.h"
#include "config/StrictPath.h"
#include "credentials/CredentialBackends.h"
#include "credentials/CredentialMatcher.h"
#include "importer/BookmarkParsers.h"
#include "importer/BrowserProfileDiscovery.h"
#include "importer/ProfileSnapshot.h"
#include "model/AgentSessionFile.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <QQmlEngine>
#include <QTemporaryDir>
#include <sqlite3.h>

#include <cstdio>
#include <type_traits>

using namespace Ravel;

static_assert(!std::is_copy_constructible_v<SecretBytes>);
static_assert(!std::is_copy_assignable_v<SecretString>);
static_assert(!std::is_copy_constructible_v<CredentialSecret>);
static_assert(std::is_nothrow_move_constructible_v<CredentialSecret>);

namespace {
int checks = 0;
int failures = 0;
void check(bool ok, char const* name)
{
    ++checks;
    if (!ok) {
        ++failures;
        std::fprintf(stderr, "FAIL %s\n", name);
    }
}

void secrets()
{
    SecretBytes first(32);
    first.data()[0] = 42;
    auto* address = first.data();
    SecretBytes second(std::move(first));
    check(first.isEmpty() && second.data() == address && address[0] == 42, "move transfers the mapping");
    auto pageSize = ::sysconf(_SC_PAGESIZE);
    check(reinterpret_cast<uintptr_t>(address) % pageSize == 0, "page aligned");
    QFile maps("/proc/self/smaps");
    check(maps.open(QIODevice::ReadOnly), "read mapping flags");
    auto const lines = maps.readAll().split('\n');
    bool found = false;
    for (auto const& line : lines) {
        if (line.startsWith(QByteArray::number(reinterpret_cast<quintptr>(address), 16) + '-'))
            found = true;
        if (found && line.startsWith("VmFlags:")) {
            check(line.contains(" dd"), "mapping excluded from dumps");
            break;
        }
    }
    second.wipe();
    unsigned char residency;
    check(::mincore(address, pageSize, &residency) == -1 && errno == ENOMEM, "wiped storage unmapped");
    qputenv("GITHUB_TOKEN", "test-only");
    qputenv("OP_SERVICE_ACCOUNT_TOKEN", "test-only");
    qputenv("HTTP_PROXY", "preserved");
    HostEnvironment::scrubSecrets();
    auto const env = HostEnvironment::forHostPrograms();
    check(!env.contains("GITHUB_TOKEN") && !env.contains("OP_SERVICE_ACCOUNT_TOKEN") && env.value("HTTP_PROXY") == "preserved", "host scrub");
    check(!qEnvironmentVariableIsSet("OP_SERVICE_ACCOUNT_TOKEN"), "removed from process environment");
    auto contains = [](QString const& provider, QByteArray const& key) {
        HostEnvironment::Envp child(provider);
        for (auto** line = child.get(); *line; ++line) {
            if (QByteArrayView(*line).startsWith(key))
                return true;
        }
        return false;
    };
    check(contains("1password", "OP_SERVICE_ACCOUNT_TOKEN=") && !contains("1password", "HTTP_PROXY=")
            && !contains("pass", "OP_SERVICE_ACCOUNT_TOKEN=") && !contains({}, "OP_SERVICE_ACCOUNT_TOKEN="),
        "backend token scoped to the selected provider");
    auto const key = AgentSessionFile::randomBytes(32);
    auto const sealed = AgentSessionFile::seal("data", key, AgentSessionFile::randomBytes(16), "profile-a");
    check(AgentSessionFile::open(sealed, key, "profile-a") == QByteArray("data")
            && !AgentSessionFile::open(sealed, key, "profile-b"), "agent data bound to profile");
}

void credentials()
{
    CredentialEntry entry;
    entry.itemId = "item";
    auto matches = [&](QString const& stored, QString const& page) {
        entry.hostRules = { CredentialMatcher::hostRule(stored) };
        return CredentialMatcher::entryMatchesOrigin(entry, CredentialMatcher::parseEligibleOrigin(page));
    };
    check(!matches("bank.com", "https://bank.com.evil.com/"), "label boundary");
    check(!matches("https://localhost", "http://localhost"), "no scheme downgrade");
    check(!matches("https://localhost:8443", "https://localhost:8444"), "exact port");
    check(matches("https://[::1]:8443", "https://[0:0::1]:8443"), "IPv6 canonicalization");
    check(matches(QString::fromUtf8("münchen.de"), "https://xn--mnchen-3ya.de"), "bare IDN");
    for (auto suffix : { "ts.net", "supabase.co", "hf.space", "trycloudflare.com", "github.io" })
        check(!matches(suffix, QString("https://other.") + suffix), "tenant boundary");
    check(!CredentialMatcher::isValidItemId("folder/../outside"), "no parent segments");
    CredentialSecret item;
    check(CredentialBackends::parseKeepassxcShowOutput("UserName: one\nPassword: two\nNotes: notes\nPassword: three\n", item)
            && item.password == u"two", "notes cannot override fields");
    QString normalized;
    check(!FallbackLauncher::isLaunchableHttpUrl("https://example.org/" + QString(8200, 'a'), normalized)
            && !FallbackLauncher::isLaunchableHttpUrl("https://user:pass@example.org", normalized), "fallback URL guard");
    check(!ContextActionParser::isSafeHttpUrl("http://127.1/", normalized), "media rejects local addresses");
}

void trust(QString const& base)
{
    auto const file = LocalTrustStore::path();
    auto const write = [](QString const& name, QByteArray const& bytes) {
        check(SafeStateFile::write(name, bytes), "write fixture");
    };
    auto const hash = LocalTrustStore::digest("source");
    auto const changed = LocalTrustStore::digest("sourcf");
    for (auto group : { "chrome_qml", "actions", "boosts_js", "automation", "commands" }) {
        check(!LocalTrustStore::approved(group, "test", base, hash), "default deny");
        check(LocalTrustStore::approve(group, "test", base, hash) && LocalTrustStore::approved(group, "test", base, hash), "approval persists");
        check(!LocalTrustStore::approved(group, "test", base, changed), "one byte change revokes");
    }
    auto const hijack = ContextActionParser::parseToml("id = \"builtin:copy-markdown-link\"\nlabel = \"Test\"\nscopes = [\"page\"]\ncommand = [\"echo\"]\n");
    check(hijack.actions.isEmpty() && !hijack.errors.isEmpty(), "reserved action ID");
    auto const actionsDir = base + "/actions";
    auto const path = actionsDir + "/example.toml";
    QByteArray const command = "id = \"example\"\nlabel = \"Example\"\nscopes = [\"page\"]\ncommand = [\"echo\"]\n";
    write(path, command);
    ContextActionsManager actions(nullptr);
    actions.setActionsDirForTesting(actionsDir, false);
    auto const enabled = [&] { return actions.customActions().value(0).toMap().value("enabled").toBool(); };
    check(actions.customActions().size() == 1 && !enabled(), "external action not approved");
    check(LocalTrustStore::approve("actions", "command:example", path, LocalTrustStore::digest(command)) && enabled(), "approved action");
    write(path, command + " ");
    check(!actions.executeAction("example", { { "url", "https://example.org/" } }), "edit revokes before watcher reload");
    actions.reload();
    check(!enabled(), "one byte action edit cancels approval");

    auto const scripts = base + "/boosts";
    auto const scriptPath = scripts + "/example.org.js";
    write(scriptPath, "void 0");
    RavelConfig scriptConfig(false);
    scriptConfig.setBoostsAllowJs(true);
    BoostsManager boosts(nullptr);
    boosts.setConfigForTesting(&scriptConfig);
    boosts.setBoostsDirForTesting(scripts, false);
    auto const js = [&] { return boosts.combinedJsForUrl("https://example.org/"); };
    check(js().isEmpty() && boosts.scriptDomains().size() == 1, "external script denied");
    check(boosts.confirmScripts(boosts.scriptDomains(), boosts.scriptRevision()) && js() == "void 0", "approve scripts");
    write(scriptPath, "void 1");
    check(js().isEmpty(), "script edit revoked before watcher reload");
    boosts.reload();
    check(js().isEmpty(), "script edit cancels approval");

    QQmlEngine engine;
    ChromeResolver resolver(false);
    resolver.setAllowCustomQml(true);
    resolver.setQmlEngine(&engine);
    resolver.setOverrideDirForTesting(base, false);
    auto const slot = base + "/Sidebar.qml";
    QByteArray const source = "import QtQuick\nItem {}\n";
    write(slot, source);
    check(!resolver.hasValidOverride("Sidebar"), "unapproved chrome");
    auto approve = [&](QByteArray const& bytes) {
        check(LocalTrustStore::approve("chrome_qml", "Sidebar", slot, LocalTrustStore::digest(bytes)), "approve chrome");
        resolver.reload();
    };
    approve(source);
    check(resolver.resolveComponent("Sidebar") == QUrl("qrc:/ravel-chrome/override/Sidebar.qml"), "virtual base");
    write(slot, source + " ");
    resolver.reload();
    check(!resolver.hasValidOverride("Sidebar"), "changed chrome blocked");
    QByteArray const imported = "import QtQuick\nimport \"./evil.js\" as Other\nItem {}\n";
    write(base + "/evil.js", ".pragma library\nvar test = 1;");
    write(slot, imported);
    approve(imported);
    check(!resolver.hasValidOverride("Sidebar"), "relative script cannot load from disk");

    QString const config = base + "/config.toml";
    auto const theme = base + "/theme.toml";
    QByteArray const settings = "[automation]\nenabled = true\ndefault_trust = \"read-only\"\n"
                                "[fallback]\nbrowser = \"/custom/browser\"\n[rules]\neditor = [\"editor\", \"{file}\"]\n";
    write(config, settings);
    RavelConfig cfg(false);
    cfg.loadFromPaths(config, theme, false);
    check(!cfg.automationEnabled() && cfg.fallbackBrowser() == "auto" && cfg.rulesEditor().isEmpty(), "config requests gated");
    for (auto const& review : cfg.localReviews())
        LocalTrustStore::accept(review.toMap().value("token").toString());
    write(config, settings + "# comment\n");
    write(theme, "[broken\n");
    cfg.loadFromPaths(config, theme, false);
    check(cfg.automationEnabled() && cfg.fallbackBrowser() == "/custom/browser" && !cfg.rulesEditor().isEmpty(), "approved policy survives broken theme and comment");
    write(config, QByteArray(settings).replace("read-only", "full-control"));
    cfg.loadFromPaths(config, theme, false);
    check(!cfg.automationEnabled(), "policy escalation blocked");
    QFile::remove(theme);
    write(config, "");
    cfg.loadFromPaths(config, theme, false);
    cfg.setPersistenceEnabled(true);
    cfg.setAutomationEnabled(true);
    cfg.setFallbackBrowser("/interactive/browser");
    cfg.flushPendingWrites();
    RavelConfig restart(false);
    restart.loadFromPaths(config, theme, false);
    check(restart.automationEnabled() && restart.fallbackBrowser() == "/interactive/browser", "Settings auto-approval survives restart");

    write(file, R"({"version":99,"approved":{}})");
    QJsonObject root;
    auto denied = [&] { return !LocalTrustStore::load(root) && root.isEmpty() && !LocalTrustStore::approve("commands", "key", base, hash); };
    check(denied(), "future version read and write protected");
    check(QFile::remove(file) && ::mkfifo(QFile::encodeName(file).constData(), 0600) == 0 && denied(), "FIFO denied");
    check(QFile::remove(file) && QFile::link(config, file) && denied(), "symlink denied");
    QFile::remove(file);
    write(QFileInfo(file).absolutePath() + "/rule-approvals.json", R"({"version":1,"approved":[{"program":"example"}]})");
    check(LocalTrustStore::load(root) && root.value("approved").toObject().value("rules_run").toArray().size() == 1, "legacy approvals migrated");
}

void importer(QString const& base)
{
    ImportEnv env { base, base + "/config", base + "/cache", base + "/data", {} };
    auto const outside = base + "/outside";
    auto const dbPath = outside + "/places.sqlite";
    QDir().mkpath(outside);
    sqlite3* db = nullptr;
    check(sqlite3_open(QFile::encodeName(dbPath).constData(), &db) == SQLITE_OK, "create SQLite fixture");
    check(sqlite3_exec(db, "CREATE TABLE moz_bookmarks(id INTEGER PRIMARY KEY, type, fk, parent, position, title, guid);"
        "CREATE TABLE moz_places(id, url, title);"
        "WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<5000) "
        "INSERT INTO moz_places SELECT 1,'https://example.org/',x FROM n;"
        "INSERT INTO moz_bookmarks SELECT rowid,1,1,0,0,'','' FROM moz_places;", nullptr, nullptr, nullptr) == SQLITE_OK, "nonunique fixture");
    sqlite3_close(db);
    check(SafeStateFile::write(base + "/.mozilla/firefox/profiles.ini", "[Profile0]\nName=Escape\nIsRelative=0\nPath=" + outside.toUtf8() + "\n"), "profile fixture");
    check(BrowserProfileDiscovery::discoverProfiles(env).isEmpty(), "production root containment");
    auto const wal = dbPath + "-wal";
    check(QFile::link(dbPath, wal) && openStrictRead(wal) < 0 && errno == ELOOP && !snapshotFirefoxPlaces(outside, env, {}).isValid(), "linked WAL denied");
    QFile::remove(wal);
    ImportProfile profile;
    profile.profilePath = outside;
    QElapsedTimer timer;
    timer.start();
    auto const tree = parseFirefoxPlaces(profile, env, {}, QDeadlineTimer(1000));
    check(!tree.error.isEmpty() && timer.elapsed() < 2000, "nonunique Cartesian join refused");
    check(sqlite3_open(QFile::encodeName(dbPath).constData(), &db) == SQLITE_OK, "open recursive fixture");
    check(sqlite3_exec(db, "DROP TABLE moz_places; CREATE VIEW moz_places AS WITH RECURSIVE n(x) AS "
        "(VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<5000) SELECT 1 AS id, x AS url, x AS title FROM n;",
        nullptr, nullptr, nullptr) == SQLITE_OK, "recursive view fixture");
    sqlite3_close(db);
    timer.restart();
    check(!parseFirefoxPlaces(profile, env, {}, QDeadlineTimer(1000)).error.isEmpty() && timer.elapsed() < 2000, "recursive view refused");
    auto const html = base + "/deep.html";
    check(SafeStateFile::write(html, QByteArray("<DL>").repeated(5000)) && parseNetscapeHtml(html).counts.truncated, "HTML nesting bounded");
}
}

int main(int argc, char** argv)
{
    QTemporaryDir dir;
    if (!dir.isValid())
        return 2;
    qputenv("XDG_STATE_HOME", dir.filePath("state").toUtf8());
    qputenv("XDG_CONFIG_HOME", dir.filePath("config").toUtf8());
    QGuiApplication app(argc, argv);
    secrets();
    credentials();
    trust(dir.filePath("config/review"));
    importer(dir.path());
    std::printf("secret hygiene and trust: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
