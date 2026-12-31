// RAV-57 M2: the shell reads config.toml exactly as the CLI and raveld do.
//
// The Rust test `crates/ravel-ipc/tests/config_parity.rs` writes, for every file in
// tests/fixtures/config-parity, whether the Rust loader accepts it and the automation settings it
// yields (kill switch, trust, logins, web, domains); `fuzz.expected.json` holds 1000 mutated files with
// their results (plus [rules], the rules.toml kill switch). This test loads the same bytes through the shell's real loading path
// (RavelConfig::loadFromPaths: size cap, UTF-8, TOML, validation) and must reach the same JSON.
// A file Rust refuses must also leave automation off in the shell.

#include "config/ConfigTomlEditor.h"
#include "config/RavelConfig.h"
#include "config/TomlReader.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <iostream>

using Ravel::ConfigEditMap;
using Ravel::ConfigTomlEditor;
using Ravel::ConfigTomlValue;
using Ravel::RavelConfig;

namespace {

int g_failures = 0;
int g_checks = 0;

void expect(bool cond, QString const& msg)
{
    ++g_checks;
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << "\n";
        ++g_failures;
    }
}

QString fixtureDir()
{
    return QStringLiteral(RAVEL_REPO_ROOT_DIR "/tests/fixtures/config-parity");
}

QByteArray readBytes(QString const& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

QJsonValue optionalString(std::optional<QString> const& v)
{
    return v.has_value() ? QJsonValue(*v) : QJsonValue(QJsonValue::Null);
}

bool loadTempConfig(QTemporaryDir const& dir, QString const& fileName, QByteArray const& bytes, RavelConfig& cfg)
{
    QString const path = dir.filePath(fileName);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(bytes) != bytes.size()) {
        expect(false, QStringLiteral("write temp %1").arg(fileName));
        return false;
    }
    f.close();
    cfg.loadFromPaths(path, QString(), /*watchFiles=*/false);
    // Compare parsed settings after the fixture's local permission review.
    for (auto const& review : cfg.localReviews()) {
        auto const row = review.toMap();
        if (row.value("group").toString() == "automation")
            expect(cfg.approveLocalChange(row.value("token").toString()), QStringLiteral("approve temporary automation fixture"));
    }
    return true;
}

void loadFixtureConfig(QTemporaryDir const& dir, QString const& fileName, QString const& subdir, QString const& name, RavelConfig& cfg)
{
    QByteArray const bytes = readBytes(QDir(fixtureDir()).filePath(subdir + name));
    expect(!bytes.isEmpty(), QStringLiteral("fixture %1 exists").arg(name));
    loadTempConfig(dir, fileName, bytes, cfg);
}

// The shell's view of one config file, in the Rust test's JSON shape.
QJsonObject summarize(QTemporaryDir const& dir, QByteArray const& bytes)
{
    RavelConfig cfg(/*autoLoadFromDisk=*/false);
    if (!loadTempConfig(dir, QStringLiteral("config.toml"), bytes, cfg))
        return {};
    if (!cfg.lastConfigValid()) {
        expect(!cfg.automationEnabled(), QStringLiteral("a refused config leaves automation off"));
        return QJsonObject { { QStringLiteral("ok"), false } };
    }

    QJsonObject spaces;
    for (QString const& key : cfg.configuredAutomationSpaceKeys()) {
        std::optional<RavelConfig::SpaceAutomationPolicy> const policy = cfg.rawSpaceAutomationPolicy(key);
        if (!policy)
            continue;
        spaces.insert(key, QJsonObject {
                               { QStringLiteral("trust"), optionalString(policy->trust) },
                               { QStringLiteral("logins"), optionalString(policy->logins) },
                               { QStringLiteral("web"), optionalString(policy->web) },
                               { QStringLiteral("allow_agent_auth"), policy->allowAgentAuth },
                               { QStringLiteral("allowed_domains"), QJsonArray::fromStringList(policy->allowedDomains) },
                           });
    }
    return QJsonObject {
        { QStringLiteral("ok"), true },
        { QStringLiteral("scrolling"),
            QJsonObject {
                { QStringLiteral("smooth"), cfg.scrollingSmooth() },
            } },
        { QStringLiteral("privacy"),
            QJsonObject {
                { QStringLiteral("block_ads_and_trackers"), cfg.privacyBlockAdsAndTrackers() },
                { QStringLiteral("hide_cookie_popups"), cfg.privacyHideCookiePopups() },
                { QStringLiteral("update_lists_daily"), cfg.privacyUpdateListsDaily() },
                { QStringLiteral("allowed_sites"), QJsonArray::fromStringList(cfg.privacyAllowedSites()) },
            } },
        { QStringLiteral("automation"),
            QJsonObject {
                { QStringLiteral("enabled"), cfg.automationEnabled() },
                { QStringLiteral("automation_space_enabled"), cfg.automationSpaceEnabled() },
                { QStringLiteral("default_trust"), cfg.automationDefaultTrust() },
                { QStringLiteral("allow_agent_auth"), cfg.automationAllowAgentAuth() },
                { QStringLiteral("spaces"), spaces },
            } },
        // [rules] enabled = false is a kill switch for rules.toml, like automation's.
        { QStringLiteral("rules"),
            QJsonObject {
                { QStringLiteral("enabled"), cfg.rulesEnabled() },
                { QStringLiteral("allow_run"), cfg.rulesAllowRun() },
            } },
    };
}

// The shell walks only the sections it knows: one Rust knows and the shell doesn't would be
// skipped as "unknown" (RAV-57 review: main's [rules]). Rust writes its list to this fixture.
void testKnownSectionsMatchRust()
{
    QJsonArray const rust = QJsonDocument::fromJson(readBytes(QDir(fixtureDir()).filePath(QStringLiteral("known-sections.json")))).array();
    QStringList rustList;
    for (QJsonValue const& v : rust)
        rustList.append(v.toString());
    QStringList const shellList = RavelConfig::knownConfigSections();
    expect(!rustList.isEmpty(), QStringLiteral("known-sections.json is present"));
    expect(shellList == rustList,
        QStringLiteral("the shell's config.toml sections match Rust's KNOWN_SECTION_FIELDS: shell [%1], Rust [%2]")
            .arg(shellList.join(QStringLiteral(", ")), rustList.join(QStringLiteral(", "))));
}

QString compact(QJsonObject const& o)
{
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void testFixturesMatchRust(QTemporaryDir const& dir)
{
    QDir const fixtures(fixtureDir());
    QStringList const names = fixtures.entryList({ QStringLiteral("*.toml") }, QDir::Files, QDir::Name);
    expect(names.size() >= 80, QStringLiteral("found the shared config fixtures (%1)").arg(names.size()));
    int automationAgree = 0;
    for (QString const& name : names) {
        QString const expectedPath = fixtures.filePath(QString(name).replace(QStringLiteral(".toml"), QStringLiteral(".expected.json")));
        QJsonObject const expected = QJsonDocument::fromJson(readBytes(expectedPath)).object();
        expect(!expected.isEmpty(), QStringLiteral("fixture %1 has a .expected.json").arg(name));
        QJsonObject const got = summarize(dir, readBytes(fixtures.filePath(name)));
        expect(got == expected,
            QStringLiteral("fixture %1: shell %2, Rust %3").arg(name, compact(got), compact(expected)));
        bool const gotOn = got.value(QStringLiteral("automation")).toObject().value(QStringLiteral("enabled")).toBool();
        bool const wantOn = expected.value(QStringLiteral("automation")).toObject().value(QStringLiteral("enabled")).toBool();
        if (gotOn == wantOn)
            ++automationAgree;
    }
    expect(automationAgree == names.size(),
        QStringLiteral("shell and CLI agree on automation.enabled for %1 of %2 files").arg(automationAgree).arg(names.size()));
    std::cout << "config parity: " << names.size() << " fixtures, automation.enabled agrees on " << automationAgree << "\n";
}

void testFuzzCorpusMatchesRust(QTemporaryDir const& dir)
{
    QJsonArray const corpus = QJsonDocument::fromJson(readBytes(QDir(fixtureDir()).filePath(QStringLiteral("fuzz.expected.json")))).array();
    expect(corpus.size() >= 1000, QStringLiteral("fuzz corpus present (%1 cases)").arg(corpus.size()));
    int same = 0;
    int accepted = 0;
    int shown = 0;
    for (qsizetype i = 0; i < corpus.size(); ++i) {
        QJsonObject const entry = corpus.at(i).toObject();
        QString const text = entry.value(QStringLiteral("text")).toString();
        QJsonObject const expected = entry.value(QStringLiteral("summary")).toObject();
        QJsonObject const got = summarize(dir, text.toUtf8());
        if (got == expected) {
            ++same;
        } else if (shown++ < 10) {
            std::cerr << "fuzz case " << i << " differs:\n--- text ---\n"
                      << text.toStdString() << "\n--- shell " << compact(got).toStdString()
                      << "\n--- Rust  " << compact(expected).toStdString() << "\n";
        }
        if (expected.value(QStringLiteral("ok")).toBool())
            ++accepted;
    }
    expect(same == corpus.size(),
        QStringLiteral("fuzz: shell matches Rust on %1 of %2 mutated files").arg(same).arg(corpus.size()));
    std::cout << "config parity fuzz: " << same << "/" << corpus.size() << " match (" << accepted << " accepted by Rust)\n";
}

// The comment-preserving writer must edit keys where they are, however they're spelled, and never
// write a second copy (a duplicate key makes the whole file invalid for both parsers).
void testWriterEditsKeysInPlace()
{
    struct Case {
        char const* name;
        char const* original;
        char const* section;
        char const* key;
        char const* literal; // nullptr = remove
        char const* expected;
    };
    Case const cases[] = {
        { "quoted key", "[automation.spaces.x]\n\"trust\" = \"off\" # keep\n", "automation.spaces.x", "trust", "\"read-only\"",
            "[automation.spaces.x]\n\"trust\" = \"read-only\" # keep\n" },
        { "dotted key in parent table", "[automation]\nenabled = true\nspaces.x.trust = \"off\"\n", "automation.spaces.x", "trust",
            "\"full-control\"", "[automation]\nenabled = true\nspaces.x.trust = \"full-control\"\n" },
        { "new key in a dotted table", "[automation]\nenabled = true\nspaces.x.trust = \"off\"\n\n[theme]\nmode = \"dark\"\n",
            "automation.spaces.x", "logins", "\"sandboxed\"",
            "[automation]\nenabled = true\nspaces.x.trust = \"off\"\nspaces.x.logins = \"sandboxed\"\n\n[theme]\nmode = \"dark\"\n" },
        { "inline table", "[automation]\nspaces = { x = { trust = \"off\" } }\n", "automation.spaces.x", "trust", "\"read-only\"",
            "[automation]\nspaces = { x = { trust = \"read-only\" } }\n" },
        { "new key in an inline table", "[automation]\nspaces = { x = { trust = \"off\" } }\n", "automation.spaces.x", "logins",
            "\"sandboxed\"", "[automation]\nspaces = { x = { trust = \"off\", logins = \"sandboxed\" } }\n" },
        { "remove from an inline table", "[automation]\nspaces = { x = { trust = \"off\", web = \"public\" } }\n", "automation.spaces.x",
            "web", nullptr, "[automation]\nspaces = { x = { trust = \"off\" } }\n" },
        { "remove the last nested inline key", "[automation]\nspaces = { x = { trust = \"off\" } }\n", "automation.spaces.x",
            "trust", nullptr, "[automation]\n" },
        { "quoted header", "[\"automation\"]\nenabled = false\n", "automation", "enabled", "true", "[\"automation\"]\nenabled = true\n" },
        { "spaced header, new key", "[ automation ]\nenabled = false\n\n[theme]\nmode = \"dark\"\n", "automation", "default_trust",
            "\"read-only\"", "[ automation ]\nenabled = false\ndefault_trust = \"read-only\"\n\n[theme]\nmode = \"dark\"\n" },
        { "header look-alike inside a multi-line string", "[theme]\nfont_family = \"\"\"\n[automation]\nenabled = true\n\"\"\"\n",
            "automation", "enabled", "false",
            "[theme]\nfont_family = \"\"\"\n[automation]\nenabled = true\n\"\"\"\n\n[automation]\nenabled = false\n" },
        { "remove a dotted root key", "automation.enabled = true\n\n[theme]\nmode = \"dark\"\n", "automation", "enabled", nullptr,
            "\n[theme]\nmode = \"dark\"\n" },
        { "sub-table only implied by a deeper header", "[automation.spaces.x]\ntrust = \"off\"\n", "automation", "enabled", "true",
            "[automation.spaces.x]\ntrust = \"off\"\n\n[automation]\nenabled = true\n" },
    };
    for (Case const& c : cases) {
        ConfigEditMap edits;
        edits.insert({ QString::fromUtf8(c.section), QString::fromUtf8(c.key) },
            c.literal ? ConfigTomlValue::fromLiteral(QString::fromUtf8(c.literal)) : ConfigTomlValue::remove());
        bool ok = false;
        QString const out = ConfigTomlEditor::apply(QString::fromUtf8(c.original), edits, &ok);
        expect(ok, QStringLiteral("writer (%1): original reads").arg(QString::fromUtf8(c.name)));
        expect(out == QString::fromUtf8(c.expected),
            QStringLiteral("writer (%1): got\n%2\nwanted\n%3").arg(QString::fromUtf8(c.name), out, QString::fromUtf8(c.expected)));
        expect(Ravel::Toml::parse(out).ok, QStringLiteral("writer (%1): result is valid TOML").arg(QString::fromUtf8(c.name)));
    }

    // A file that isn't valid TOML is never edited.
    bool ok = true;
    ConfigEditMap edits;
    edits.insert({ QStringLiteral("automation"), QStringLiteral("enabled") }, ConfigTomlValue::fromLiteral(QStringLiteral("true")));
    QString const broken = QStringLiteral("[automation\nenabled = false\n");
    expect(ConfigTomlEditor::apply(broken, edits, &ok) == broken && !ok, QStringLiteral("writer leaves an unreadable file alone"));
}

// Every fixture the Rust loader accepts, written through the editor (each automation key set
// and then removed), stays valid TOML.
void testWriterKeepsFixturesValid()
{
    QDir const fixtures(fixtureDir());
    int edited = 0;
    for (QString const& name : fixtures.entryList({ QStringLiteral("*.toml") }, QDir::Files, QDir::Name)) {
        // The writer only ever edits a config.toml the loader accepted.
        QString const expectedPath = fixtures.filePath(QString(name).replace(QStringLiteral(".toml"), QStringLiteral(".expected.json")));
        if (!QJsonDocument::fromJson(readBytes(expectedPath)).object().value(QStringLiteral("ok")).toBool())
            continue;
        QByteArray const bytes = readBytes(fixtures.filePath(name));
        QString const text = QString::fromUtf8(bytes);
        ConfigEditMap set;
        set.insert({ QStringLiteral("automation"), QStringLiteral("enabled") }, ConfigTomlValue::fromLiteral(QStringLiteral("false")));
        set.insert({ QStringLiteral("automation.spaces.offspace"), QStringLiteral("trust") },
            ConfigTomlValue::fromLiteral(QStringLiteral("\"read-only\"")));
        set.insert({ QStringLiteral("automation.spaces.offspace"), QStringLiteral("allowed_domains") },
            ConfigTomlValue::fromStringArray({ QStringLiteral("example.com") }));
        set.insert({ QStringLiteral("theme"), QStringLiteral("mode") }, ConfigTomlValue::fromLiteral(QStringLiteral("\"light\"")));
        QString const written = ConfigTomlEditor::apply(text, set);
        Ravel::Toml::ParseResult const parsed = Ravel::Toml::parse(written);
        expect(parsed.ok, QStringLiteral("writer keeps %1 valid after setting keys (%2):\n%3").arg(name, parsed.error, written));
        ConfigEditMap remove;
        remove.insert({ QStringLiteral("automation.spaces.offspace"), QStringLiteral("trust") }, ConfigTomlValue::remove());
        remove.insert({ QStringLiteral("automation.spaces.offspace"), QStringLiteral("allowed_domains") }, ConfigTomlValue::remove());
        QString const removed = ConfigTomlEditor::apply(written, remove);
        expect(Ravel::Toml::parse(removed).ok, QStringLiteral("writer keeps %1 valid after removing keys:\n%2").arg(name, removed));
        ++edited;
    }
    expect(edited > 40, QStringLiteral("writer edited %1 fixtures").arg(edited));
}

void testMediaLeftPausedParity(QTemporaryDir const& dir)
{
    QString const tempFile = QStringLiteral("left-paused.toml");
    QString const subdir = QStringLiteral("media/");

    RavelConfig showCfg(false);
    loadFixtureConfig(dir, tempFile, subdir, QStringLiteral("media-left-paused-show.toml"), showCfg);
    expect(showCfg.lastConfigValid() && showCfg.mediaLeftPaused() == QStringLiteral("show"),
        QStringLiteral("media-left-paused-show.toml parses as show"));

    RavelConfig hideCfg(false);
    loadFixtureConfig(dir, tempFile, subdir, QStringLiteral("media-left-paused-hide.toml"), hideCfg);
    expect(hideCfg.lastConfigValid() && hideCfg.mediaLeftPaused() == QStringLiteral("hide"),
        QStringLiteral("media-left-paused-hide.toml parses as hide"));

    RavelConfig futureCfg(false);
    loadFixtureConfig(dir, tempFile, subdir, QStringLiteral("media-left-paused-future-value.toml"), futureCfg);
    expect(futureCfg.lastConfigValid() && futureCfg.mediaLeftPaused() == QStringLiteral("show"),
        QStringLiteral("media-left-paused-future-value.toml warns and defaults to show"));

    RavelConfig invalidCfg(false);
    loadFixtureConfig(dir, tempFile, subdir, QStringLiteral("media-left-paused-invalid-type.toml"), invalidCfg);
    expect(!invalidCfg.lastConfigValid(),
        QStringLiteral("media-left-paused-invalid-type.toml is rejected"));
}

void testPeekLinksParity(QTemporaryDir const& dir)
{
    QString const tempFile = QStringLiteral("peek-links.toml");
    QString const subdir = QStringLiteral("peek/");

    RavelConfig validCfg(false);
    loadFixtureConfig(dir, tempFile, subdir, QStringLiteral("peek-links-valid.toml"), validCfg);
    expect(validCfg.lastConfigValid()
            && !validCfg.peekNewTabLinks()
            && validCfg.peekPinnedLinks() == QStringLiteral("normal")
            && validCfg.peekTabLinks() == QStringLiteral("peek")
            && validCfg.peekSiteOverrideForUrl(QStringLiteral("https://example.com/page")) == QStringLiteral("normal")
            && validCfg.peekSiteOverrideForUrl(QStringLiteral("https://sub.example.org/x")) == QStringLiteral("peek")
            && validCfg.peekSiteOverrideForUrl(QStringLiteral("http://localhost:8080/")) == QStringLiteral("peek")
            && validCfg.peekSiteOverrideForUrl(QStringLiteral("http://127.0.0.1:8080/")) == QStringLiteral("normal"),
        QStringLiteral("peek-links-valid.toml parses pinned_links, tab_links, and [peek.sites]"));

    for (QString const& bad : {
             QStringLiteral("peek-links-invalid-value.toml"),
             QStringLiteral("peek-links-invalid-type.toml"),
             QStringLiteral("peek-links-invalid-site.toml"),
             QStringLiteral("peek-links-uppercase-site.toml"),
         }) {
        RavelConfig badCfg(false);
        loadFixtureConfig(dir, tempFile, subdir, bad, badCfg);
        expect(!badCfg.lastConfigValid(), QStringLiteral("%1 is rejected").arg(bad));
    }
}

void testUploadFoldersParity(QTemporaryDir const& dir)
{
    RavelConfig selective(false);
    loadTempConfig(dir, "selective.toml", "[automation.spaces.work]\nshared_only = true\ntrust = 'read-only'\n", selective);
    expect(selective.lastConfigValid() && selective.spaceSharedOnly("work") && !selective.spaceSharedOnly("unknown")
            && selective.spaceAutomationTrust("work") == "read-only", "Only what I share is separate from the access ceiling");
    RavelConfig malformed(false);
    loadTempConfig(dir, "bad-selective.toml", "[automation.spaces.work]\nshared_only = 1\n", malformed);
    expect(!malformed.lastConfigValid(), "shared_only requires a boolean");

    QString const tempFile = QStringLiteral("upload-folders.toml");

    RavelConfig defCfg(false);
    loadTempConfig(dir, tempFile, QByteArrayLiteral("[automation]\nenabled = false\n"), defCfg);
    expect(defCfg.lastConfigValid()
            && defCfg.automationUploadFolders() == QStringList({ QStringLiteral("~/Pictures") }),
        QStringLiteral("default upload_folders contain only ~/Pictures"));

    RavelConfig customCfg(false);
    loadTempConfig(dir, tempFile,
        QByteArrayLiteral("[automation]\nupload_folders = [\"~/Pictures/\", \"/home/user/shared//assets\", \"~/Pictures\"]\n"),
        customCfg);
    expect(customCfg.lastConfigValid()
            && customCfg.automationUploadFolders() == QStringList({ QStringLiteral("~/Pictures"), QStringLiteral("/home/user/shared/assets") }),
        QStringLiteral("custom upload_folders normalize and deduplicate identically to Rust"));

    RavelConfig emptyCfg(false);
    loadTempConfig(dir, tempFile, QByteArrayLiteral("[automation]\nupload_folders = []\n"), emptyCfg);
    expect(emptyCfg.lastConfigValid() && emptyCfg.automationUploadFolders().isEmpty(),
        QStringLiteral("explicit empty upload_folders is accepted"));

    for (QByteArray const& bad : {
             QByteArrayLiteral("[automation]\nupload_folders = [\"/\"]\n"),
             QByteArrayLiteral("[automation]\nupload_folders = [\"~\"]\n"),
             QByteArrayLiteral("[automation]\nupload_folders = [\"~/.ssh\"]\n"),
             QByteArrayLiteral("[automation]\nupload_folders = [\"~/Pictures/../Secrets\"]\n"),
             QByteArrayLiteral("[automation]\nupload_folders = [\"/etc\"]\n"),
             QByteArrayLiteral("[automation]\nupload_folders = \"~/Pictures\"\n"),
         }) {
        RavelConfig badCfg(false);
        loadTempConfig(dir, tempFile, bad, badCfg);
        expect(!badCfg.lastConfigValid(), QStringLiteral("invalid upload_folders rejected: %1").arg(QString::fromUtf8(bad).trimmed()));
    }
}

}

int main(int argc, char** argv)
{
    QTemporaryDir state;
    if (!state.isValid())
        return 2;
    qputenv("XDG_STATE_HOME", QFile::encodeName(state.path()));
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    expect(dir.isValid(), QStringLiteral("temp dir"));

    RavelConfig privacy(false);
    expect(!privacy.allowCustomQml() && !privacy.paletteEnabled(),
        QStringLiteral("custom controls and desktop search default to off"));
    expect(privacy.loadFromTomlStrings(QStringLiteral("[chrome]\nallow_custom_qml = true\n[palette]\nenabled = true\n"))
            && privacy.allowCustomQml() && privacy.paletteEnabled(),
        QStringLiteral("custom controls and desktop search honor explicit opt-in"));
    expect(!privacy.loadFromTomlStrings(QStringLiteral("[chrome]\nallow_custom_qml = \"true\"\n")),
        QStringLiteral("custom controls reject a quoted boolean"));

    testKnownSectionsMatchRust();
    testFixturesMatchRust(dir);
    testFuzzCorpusMatchesRust(dir);
    testWriterEditsKeysInPlace();
    testWriterKeepsFixturesValid();
    testMediaLeftPausedParity(dir);
    testPeekLinksParity(dir);
    testUploadFoldersParity(dir);

    if (g_failures > 0) {
        std::cerr << g_failures << " of " << g_checks << " checks failed\n";
        return 1;
    }
    std::cout << "ravel-config-parity-tests: all " << g_checks << " checks passed\n";
    return 0;
}
