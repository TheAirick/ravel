#include "boosts/BoostsManager.h"
#include "config/OnboardingManager.h"
#include "config/RavelConfig.h"
#include "vim/VimHintController.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>

#include <iostream>
#include <sys/stat.h>

using Ravel::BoostsManager;
using Ravel::OnboardingManager;
using Ravel::RavelConfig;
using Ravel::VimHintController;

namespace {

int g_failures = 0;

void expect(bool cond, QString const& msg)
{
    if (!cond) {
        std::cerr << "FAIL: " << msg.toStdString() << "\n";
        ++g_failures;
    }
}

void writeFile(QString const& path, QByteArray const& bytes, mode_t mode = 0644)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(bytes);
        f.flush();
        f.close();
        ::chmod(QFile::encodeName(path).constData(), mode);
    }
}

void testBoostDomainValidationAndMatching()
{
    QString kind;
    expect(BoostsManager::parseBoostFilenameDomain(QStringLiteral("example.com.css"), &kind) == QStringLiteral("example.com")
            && kind == QStringLiteral("css"),
        QStringLiteral("valid lowercase .css domain accepted"));
    expect(BoostsManager::parseBoostFilenameDomain(QStringLiteral("sub.example.com.js"), &kind) == QStringLiteral("sub.example.com")
            && kind == QStringLiteral("js"),
        QStringLiteral("valid subdomain .js accepted"));
    expect(BoostsManager::parseBoostFilenameDomain(QStringLiteral("localhost.css"), &kind) == QStringLiteral("localhost"),
        QStringLiteral("localhost.css accepted"));
    expect(BoostsManager::parseBoostFilenameDomain(QStringLiteral("127.0.0.1.css"), &kind) == QStringLiteral("127.0.0.1"),
        QStringLiteral("127.0.0.1.css accepted"));

    for (QString const& bad : {
             QStringLiteral("../evil.css"),
             QStringLiteral("a/b.css"),
             QStringLiteral("a\\b.css"),
             QStringLiteral("Example.com.css"),
             QStringLiteral("*.example.com.css"),
             QStringLiteral("example.com:443.css"),
             QStringLiteral("co.uk.css"),
             QStringLiteral("github.io.css"),
             QStringLiteral("com.css"),
             QStringLiteral("has space.css"),
             QStringLiteral("example.com.txt"),
             QStringLiteral(".css"),
         }) {
        expect(BoostsManager::parseBoostFilenameDomain(bad).isEmpty(),
            QStringLiteral("reject invalid boost filename '%1'").arg(bad));
    }

    // URL scheme fail-closed checks
    QString host;
    expect(BoostsManager::isWebBoostEligibleUrl(QStringLiteral("https://sub.example.com/path?q=1"), &host)
            && host == QStringLiteral("sub.example.com"),
        QStringLiteral("https URL eligible"));
    expect(BoostsManager::isWebBoostEligibleUrl(QStringLiteral("http://127.0.0.1:8080/test"), &host)
            && host == QStringLiteral("127.0.0.1"),
        QStringLiteral("http loopback URL eligible"));
    for (QString const& blockedUrl : {
             QStringLiteral("ravel://settings"),
             QStringLiteral("file:///etc/passwd"),
             QStringLiteral("about:blank"),
             QStringLiteral("data:text/html,<h1>hi</h1>"),
             QStringLiteral("javascript:alert(1)"),
             QString(),
         }) {
        expect(!BoostsManager::isWebBoostEligibleUrl(blockedUrl),
            QStringLiteral("reject non-web URL '%1'").arg(blockedUrl));
    }

    // Parent-first then specific matching
    QStringList const chain = BoostsManager::matchingDomainsForHost(QStringLiteral("a.sub.example.com"));
    QStringList const expectedChain = {
        QStringLiteral("example.com"),
        QStringLiteral("sub.example.com"),
        QStringLiteral("a.sub.example.com"),
    };
    expect(chain == expectedChain,
        QStringLiteral("parent-first matching chain exact (got %1)").arg(chain.join(QStringLiteral(","))));

    // Public suffix skipped in matching chain
    QStringList const ukChain = BoostsManager::matchingDomainsForHost(QStringLiteral("news.bbc.co.uk"));
    QStringList const expectedUk = {
        QStringLiteral("bbc.co.uk"),
        QStringLiteral("news.bbc.co.uk"),
    };
    expect(ukChain == expectedUk,
        QStringLiteral("co.uk skipped in matching chain (got %1)").arg(ukChain.join(QStringLiteral(","))));

    // Safe CSS script encoding preserves %1, quotes, </style> without chained .arg() corruption
    QString const weirdCss = QStringLiteral("body::after { content: \"%1 %2 </style> 'quoted'\"; }");
    QString const script = BoostsManager::buildCssInjectionScript(weirdCss);
    expect(script.contains(QStringLiteral("ravel-boost-css")), QStringLiteral("injection script targets ravel-boost-css"));
    expect(script.contains(QStringLiteral("%1 %2")), QStringLiteral("CSS literal %1 %2 preserved verbatim"));
}

void testBoostsManagerLoadingCapSymlinksAndStarterCreation()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    QString const boostsDir = tmp.filePath(QStringLiteral("boosts"));
    QString const dotfilesDir = tmp.filePath(QStringLiteral("dotfiles"));
    QDir().mkpath(boostsDir);
    QDir().mkpath(dotfilesDir);

    writeFile(boostsDir + QStringLiteral("/example.com.css"), "body { color: red; }\n");
    writeFile(boostsDir + QStringLiteral("/sub.example.com.css"), "body { color: blue; }\n");
    writeFile(boostsDir + QStringLiteral("/example.com.js"), "window.__boostJs = 1;\n");

    // Oversized > 256 KiB file must be ignored safely
    QByteArray oversized(BoostsManager::kMaxBoostFileBytes + 128, 'a');
    writeFile(boostsDir + QStringLiteral("/oversized.com.css"), oversized);

    // Normal symlink (NixOS/dotfiles pattern) must be followed safely
    QString const realSymlinkTarget = dotfilesDir + QStringLiteral("/linked-style.css");
    writeFile(realSymlinkTarget, "body { background: green; }\n");
    expect(QFile::link(realSymlinkTarget, boostsDir + QStringLiteral("/linked.example.org.css")),
        QStringLiteral("created symlink boost"));

    RavelConfig cfg(false);
    expect(cfg.boostsEnabled(), QStringLiteral("boosts.enabled defaults to true"));
    expect(!cfg.boostsAllowJs(), QStringLiteral("boosts.allow_js defaults to false"));

    BoostsManager mgr(nullptr);
    mgr.setConfigForTesting(&cfg);
    mgr.setBoostsDirForTesting(boostsDir, /*watchDir=*/false);

    // Oversized excluded, symlink included
    QString const linkedCss = mgr.combinedCssForUrl(QStringLiteral("https://linked.example.org/"));
    expect(linkedCss.isEmpty(),
        QStringLiteral("symlinked boost outside the directory refused"));
    expect(mgr.combinedCssForUrl(QStringLiteral("https://oversized.com/")).isEmpty(),
        QStringLiteral("oversized >256 KiB boost rejected"));

    // Parent-first ordering: example.com before sub.example.com
    QString const subCss = mgr.combinedCssForUrl(QStringLiteral("https://sub.example.com/page"));
    qsizetype const redPos = subCss.indexOf(QStringLiteral("color: red"));
    qsizetype const bluePos = subCss.indexOf(QStringLiteral("color: blue"));
    expect(redPos >= 0 && bluePos > redPos,
        QStringLiteral("parent-first CSS applied before subdomain CSS"));

    // disabled_domains filtering
    mgr.setDomainEnabled(QStringLiteral("example.com"), false);
    QString const afterDisableParent = mgr.combinedCssForUrl(QStringLiteral("https://sub.example.com/page"));
    expect(!afterDisableParent.contains(QStringLiteral("color: red"))
            && afterDisableParent.contains(QStringLiteral("color: blue")),
        QStringLiteral("disabling parent skips parent CSS while keeping subdomain CSS"));
    mgr.setDomainEnabled(QStringLiteral("example.com"), true);

    // allow_js=false default blocks JS boosts
    expect(mgr.combinedJsForUrl(QStringLiteral("https://example.com/")).isEmpty(),
        QStringLiteral("JS boost blocked while allow_js=false"));
    cfg.setBoostsAllowJs(true);
    expect(mgr.combinedJsForUrl("https://example.com/").isEmpty(), QStringLiteral("JS requires content approval"));
    expect(mgr.confirmScripts(mgr.scriptDomains(), mgr.scriptRevision()), QStringLiteral("approve reviewed JS"));
    expect(mgr.combinedJsForUrl(QStringLiteral("https://example.com/")).contains(QStringLiteral("__boostJs")),
        QStringLiteral("JS boost enabled when allow_js=true on https://"));
    expect(mgr.combinedCssForUrl("https://sub.example.com/page", true).isEmpty()
            && mgr.combinedJsForUrl("https://example.com/", true).isEmpty(),
        QStringLiteral("Private views skip even approved Boosts"));
    expect(mgr.combinedJsForUrl(QStringLiteral("ravel://settings")).isEmpty(),
        QStringLiteral("JS boost never applies to ravel://"));
    expect(mgr.combinedJsForUrl(QStringLiteral("about:blank")).isEmpty(),
        QStringLiteral("JS boost never applies to about:blank"));

    // Starter boost URL-to-domain auto-trim & strict rejection
    QVariantMap const created = mgr.createStarterBoost(QStringLiteral("https://news.ycombinator.com/newest?p=2"));
    expect(created.value(QStringLiteral("ok")).toBool()
            && created.value(QStringLiteral("created")).toBool()
            && created.value(QStringLiteral("domain")).toString() == QStringLiteral("news.ycombinator.com"),
        QStringLiteral("createStarterBoost trims full URL to domain"));
    expect(QFileInfo::exists(boostsDir + QStringLiteral("/news.ycombinator.com.css")),
        QStringLiteral("starter boost file created on disk"));

    for (QString const& badInput : {
             QStringLiteral("https://example.com:8443/path"),
             QStringLiteral("javascript:alert(1)"),
             QStringLiteral("../etc/passwd"),
             QStringLiteral("co.uk"),
             QStringLiteral("user:pass@example.com"),
             QStringLiteral("not a domain"),
         }) {
        QVariantMap const badRes = mgr.createStarterBoost(badInput);
        expect(!badRes.value(QStringLiteral("ok")).toBool(),
            QStringLiteral("createStarterBoost rejects invalid input '%1'").arg(badInput));
    }

    // RAV-40: boostStateForUrl (parent-first match, disabled state, .css + .js label, ineligible URL) & openBoostFile hook
    {
        QVariantMap const parentState = mgr.boostStateForUrl(QStringLiteral("https://news.example.com/story"));
        expect(parentState.value(QStringLiteral("eligible")).toBool()
                && parentState.value(QStringLiteral("host")).toString() == QStringLiteral("news.example.com")
                && parentState.value(QStringLiteral("exists")).toBool()
                && parentState.value(QStringLiteral("domain")).toString() == QStringLiteral("example.com")
                && parentState.value(QStringLiteral("hasCss")).toBool()
                && parentState.value(QStringLiteral("hasJs")).toBool()
                && parentState.value(QStringLiteral("enabled")).toBool()
                && parentState.value(QStringLiteral("fileLabel")).toString() == QStringLiteral("example.com.css + .js"),
            QStringLiteral("boostStateForUrl returns parent-first match with .css + .js label"));

        mgr.setDomainEnabled(QStringLiteral("example.com"), false);
        QVariantMap const disabledState = mgr.boostStateForUrl(QStringLiteral("https://news.example.com/story"));
        expect(disabledState.value(QStringLiteral("exists")).toBool()
                && !disabledState.value(QStringLiteral("enabled")).toBool(),
            QStringLiteral("boostStateForUrl reflects disabled state"));
        mgr.setDomainEnabled(QStringLiteral("example.com"), true);

        QVariantMap const noBoostState = mgr.boostStateForUrl(QStringLiteral("https://unboosted.example.net/"));
        expect(noBoostState.value(QStringLiteral("eligible")).toBool()
                && noBoostState.value(QStringLiteral("host")).toString() == QStringLiteral("unboosted.example.net")
                && !noBoostState.value(QStringLiteral("exists")).toBool()
                && noBoostState.value(QStringLiteral("domain")).toString().isEmpty(),
            QStringLiteral("boostStateForUrl reports eligible=true, exists=false when no files exist"));

        QVariantMap const internalState = mgr.boostStateForUrl(QStringLiteral("ravel://settings"));
        expect(!internalState.value(QStringLiteral("eligible")).toBool()
                && !internalState.value(QStringLiteral("exists")).toBool(),
            QStringLiteral("boostStateForUrl reports ineligible for ravel://settings"));

        QString openedPath;
        mgr.setOpenFolderHookForTesting([&openedPath](QString const& p) {
            openedPath = p;
            return true;
        });
        expect(mgr.openBoostFile(QStringLiteral("example.com")),
            QStringLiteral("openBoostFile succeeds for existing domain"));
        expect(openedPath.endsWith(QStringLiteral("/example.com.css")),
            QStringLiteral("openBoostFile passes exact css path to hook (got %1)").arg(openedPath));
        expect(!mgr.openBoostFile(QStringLiteral("../etc/passwd")),
            QStringLiteral("openBoostFile rejects path traversal"));
        expect(!mgr.openBoostFile(QStringLiteral("missing.example.org")),
            QStringLiteral("openBoostFile returns false when file does not exist"));
        mgr.setOpenFolderHookForTesting(nullptr);
    }
}

void testVimHintLabelGenerator()
{
    // Verify prefix-free, unique, deterministic for 1..200 elements across alphabets
    auto checkSet = [](int count, QString const& alphabet, QString const& labelDesc) {
        QStringList const labels = VimHintController::generateHintLabels(count, alphabet);
        QStringList const again = VimHintController::generateHintLabels(count, alphabet);
        expect(labels.size() == count,
            QStringLiteral("%1: expected %2 labels (got %3)").arg(labelDesc).arg(count).arg(labels.size()));
        expect(labels == again, QStringLiteral("%1: deterministic across calls").arg(labelDesc));

        QSet<QString> unique(labels.begin(), labels.end());
        expect(unique.size() == count, QStringLiteral("%1: all %2 labels unique").arg(labelDesc).arg(count));

        // Check prefix-free property across every pair
        bool prefixCollision = false;
        for (int i = 0; i < labels.size() && !prefixCollision; ++i) {
            for (int j = 0; j < labels.size(); ++j) {
                if (i != j && labels.at(j).startsWith(labels.at(i))) {
                    prefixCollision = true;
                    break;
                }
            }
        }
        expect(!prefixCollision, QStringLiteral("%1: labels are strictly prefix-free").arg(labelDesc));
    };

    for (int count : { 1, 4, 9, 10, 50, 81, 82, 200 }) {
        checkSet(count, QStringLiteral("asdfghjkl"), QStringLiteral("default9_n%1").arg(count));
        checkSet(count, QStringLiteral("jfkd"), QStringLiteral("min4_n%1").arg(count));
    }

    // Invalid hint_chars fallback to "asdfghjkl"
    for (QString const& badChars : {
             QString(),
             QStringLiteral("abc"),
             QStringLiteral("aabbcc"),
             QStringLiteral("asdf12"),
             QStringLiteral("as df"),
         }) {
        bool ok = true;
        QString const norm = RavelConfig::normalizeVimHintChars(badChars, &ok);
        expect(!ok && norm == QStringLiteral("asdfghjkl"),
            QStringLiteral("invalid hint_chars '%1' falls back to asdfghjkl").arg(badChars));
        QStringList const fallbackLabels = VimHintController::generateHintLabels(5, badChars);
        QStringList const defaultLabels = VimHintController::generateHintLabels(5, QStringLiteral("asdfghjkl"));
        expect(fallbackLabels == defaultLabels,
            QStringLiteral("generateHintLabels falls back cleanly for '%1'").arg(badChars));
    }

    // S1: Hard C++ hint-count cap at 250 (protects shell UI against hostile 20k-hint pages)
    QJsonArray hugeTargets;
    for (int i = 0; i < 1500; ++i) {
        QJsonObject t;
        t.insert(QStringLiteral("idx"), i);
        t.insert(QStringLiteral("x"), 10.0);
        t.insert(QStringLiteral("y"), 10.0 + i);
        t.insert(QStringLiteral("w"), 80.0);
        t.insert(QStringLiteral("h"), 20.0);
        t.insert(QStringLiteral("href"), QStringLiteral("https://example.com/item/%1").arg(i));
        t.insert(QStringLiteral("isEditable"), false);
        hugeTargets.append(t);
    }
    auto const capped = VimHintController::parseAndCapTargets(
        hugeTargets,
        /*backgroundMode=*/false,
        QStringLiteral("asdfghjkl"));
    expect(capped.size() == VimHintController::kMaxHintTargets,
        QStringLiteral("S1: >250 targets hard-capped at 250 in C++ (got %1)").arg(capped.size()));
    QSet<QString> cappedLabels;
    for (auto const& item : capped)
        cappedLabels.insert(item.label);
    expect(cappedLabels.size() == VimHintController::kMaxHintTargets,
        QStringLiteral("S1: all 250 capped hint labels are unique"));

    // N2: Background-tab mode (`F`) strictly filters to navigable http:// and https:// links only
    QJsonArray mixedTargets;
    auto addTarget = [&](int idx, QString const& href, bool editable = false) {
        QJsonObject t;
        t.insert(QStringLiteral("idx"), idx);
        t.insert(QStringLiteral("x"), 10.0);
        t.insert(QStringLiteral("y"), 10.0);
        t.insert(QStringLiteral("w"), 100.0);
        t.insert(QStringLiteral("h"), 24.0);
        t.insert(QStringLiteral("href"), href);
        t.insert(QStringLiteral("isEditable"), editable);
        mixedTargets.append(t);
    };
    addTarget(0, QStringLiteral("https://example.com/good"));
    addTarget(1, QStringLiteral("http://127.0.0.1:8080/local"));
    addTarget(2, QStringLiteral("javascript:alert(1)"));
    addTarget(3, QStringLiteral("file:///etc/passwd"));
    addTarget(4, QStringLiteral("ravel://settings"));
    addTarget(5, QString(), /*editable=*/false); // plain button
    addTarget(6, QString(), /*editable=*/true);  // plain input

    auto const bgTargets = VimHintController::parseAndCapTargets(
        mixedTargets,
        /*backgroundMode=*/true,
        QStringLiteral("asdfghjkl"));
    expect(bgTargets.size() == 2
            && bgTargets.at(0).href == QStringLiteral("https://example.com/good")
            && bgTargets.at(1).href == QStringLiteral("http://127.0.0.1:8080/local"),
        QStringLiteral("N2: background-tab mode keeps only http/https links (got %1)").arg(bgTargets.size()));

    // M1: Editable probe script guards IFRAME/FRAME/OBJECT/EMBED and document.designMode
    QString const probeScript = VimHintController::buildCollectHintsScript(42, false);
    expect(probeScript.contains(QStringLiteral("designMode"))
            && probeScript.contains(QStringLiteral("IFRAME"))
            && probeScript.contains(QStringLiteral("FRAME"))
            && probeScript.contains(QStringLiteral("OBJECT"))
            && probeScript.contains(QStringLiteral("EMBED")),
        QStringLiteral("M1: collect script fails closed on iframe/frame/object/embed and designMode"));

    // S4 & N1: C++/Rust [vim] hint_chars validation parity and clean category resets
    RavelConfig cfgValid(false);
    expect(cfgValid.loadFromTomlStrings(QStringLiteral("[vim]\nenabled = false\nhint_chars = \"JFKDLS\"\n")),
        QStringLiteral("S4: valid uppercase hint_chars normalizes to lowercase"));
    expect(!cfgValid.vimEnabled() && cfgValid.vimHintChars() == QStringLiteral("jfkdls"),
        QStringLiteral("S4: parsed vim config values match expected"));

    for (QString const& badToml : {
             QStringLiteral("[vim]\nhint_chars = \"\"\n"),
             QStringLiteral("[vim]\nhint_chars = \"abc\"\n"),
             QStringLiteral("[vim]\nhint_chars = \"aabbcc\"\n"),
             QStringLiteral("[vim]\nhint_chars = \"asdf12\"\n"),
             QStringLiteral("[vim]\nhint_chars = \"as df\"\n"),
         }) {
        RavelConfig cfgBad(false);
        expect(!cfgBad.loadFromTomlStrings(badToml),
            QStringLiteral("S4: C++ rejects invalid vim.hint_chars identically to Rust: %1").arg(badToml.trimmed()));
    }

    // N1: resetCategory("actions") does NOT reset vim keys, while resetCategory("vim") does
    RavelConfig cfgReset(false);
    cfgReset.setActionsEnabled(false);
    cfgReset.setVimEnabled(false);
    expect(cfgReset.setVimHintChars(QStringLiteral("jfkdls")), QStringLiteral("N1: set custom vim hint_chars"));
    cfgReset.resetCategory(QStringLiteral("actions"));
    expect(cfgReset.actionsEnabled(), QStringLiteral("N1: resetCategory(actions) resets actions.enabled"));
    expect(!cfgReset.vimEnabled() && cfgReset.vimHintChars() == QStringLiteral("jfkdls"),
        QStringLiteral("N1: resetCategory(actions) leaves vim settings untouched"));
    cfgReset.resetCategory(QStringLiteral("vim"));
    expect(cfgReset.vimEnabled() && cfgReset.vimHintChars() == QStringLiteral("asdfghjkl"),
        QStringLiteral("N1: resetCategory(vim) resets vim settings cleanly"));
}

void testOnboardingPersistenceAndReadOnlyConfig()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid"));

    QString const statePath = tmp.filePath(QStringLiteral("state/ravel/onboarding.json"));
    QString const cfgPath = tmp.filePath(QStringLiteral("config/ravel/config.toml"));
    QString const sessionPath = tmp.filePath(QStringLiteral("state/ravel/session.json"));

    // 1. Truly fresh profile auto-shows onboarding
    OnboardingManager mgr(nullptr);
    mgr.setPathsForTesting(statePath, cfgPath, sessionPath);
    expect(!mgr.isCompleted(), QStringLiteral("fresh profile not completed"));
    expect(mgr.shouldAutoShow(), QStringLiteral("fresh profile auto-shows onboarding"));

    // 2. Existing config.toml skips auto-show (do not interrupt existing users!)
    writeFile(cfgPath, "[theme]\nmode = \"dark\"\n");
    expect(!mgr.shouldAutoShow(), QStringLiteral("existing config.toml suppresses auto-show"));
    QFile::remove(cfgPath);
    expect(mgr.shouldAutoShow(), QStringLiteral("removing config.toml restores auto-show"));

    // 3. Existing session.json skips auto-show
    writeFile(sessionPath, "{\"version\":1}\n");
    expect(!mgr.shouldAutoShow(), QStringLiteral("existing session.json suppresses auto-show"));
    QFile::remove(sessionPath);

    // 4. Read-only NixOS/Home-Manager symlink for config.toml still allows completing onboarding cleanly
    QString const storeTarget = tmp.filePath(QStringLiteral("nix-store/ravel-config.toml"));
    writeFile(storeTarget, "[theme]\nmode = \"dark\"\n", 0444);
    QDir().mkpath(QFileInfo(cfgPath).absolutePath());
    expect(QFile::link(storeTarget, cfgPath), QStringLiteral("created read-only config.toml symlink"));

    expect(mgr.complete(), QStringLiteral("complete() writes onboarding.json cleanly with read-only config.toml"));
    expect(mgr.isCompleted(), QStringLiteral("onboarding marked completed"));
    expect(!mgr.shouldAutoShow(), QStringLiteral("completed onboarding does not re-show"));

    // Verify JSON payload and permissions
    QFile f(statePath);
    expect(f.open(QIODevice::ReadOnly), QStringLiteral("onboarding.json exists and is readable"));
    QJsonDocument const doc = QJsonDocument::fromJson(f.readAll());
    f.close();
    expect(doc.isObject()
            && doc.object().value(QStringLiteral("completed")).toBool(false)
            && doc.object().value(QStringLiteral("version")).toInt(0) == 1,
        QStringLiteral("onboarding.json contains {completed: true, version: 1}"));

    struct stat st {};
    expect(::lstat(QFile::encodeName(statePath).constData(), &st) == 0 && ((st.st_mode & 0777) == 0600),
        QStringLiteral("onboarding.json has 0600 permissions"));

    // Fresh instance reading persisted onboarding.json stays completed even without config.toml
    QFile::remove(cfgPath);
    OnboardingManager mgr2(nullptr);
    mgr2.setPathsForTesting(statePath, cfgPath, sessionPath);
    expect(mgr2.isCompleted() && !mgr2.shouldAutoShow(),
        QStringLiteral("second launch sees onboarding.json completed and skips auto-show"));

    // 5. Closed halfway: it comes back where it was left, although its choices made a config.toml
    QString const halfPath = tmp.filePath(QStringLiteral("half/onboarding.json"));
    OnboardingManager half(nullptr);
    half.setPathsForTesting(halfPath, cfgPath, sessionPath);
    half.show();
    expect(half.isOpen() && half.step() == 0, QStringLiteral("a first run starts at the first screen"));
    expect(half.saveProgress(3, { 1, 2, 3 }, { QStringLiteral("Firefox") }, QStringLiteral("fuzzel")), QStringLiteral("progress is saved"));
    writeFile(cfgPath, "[theme]\nmode = \"dark\"\n");
    writeFile(sessionPath, "{\"version\":1}\n");
    OnboardingManager resumed(nullptr);
    resumed.setPathsForTesting(halfPath, cfgPath, sessionPath);
    expect(resumed.shouldAutoShow(), QStringLiteral("a welcome closed halfway comes back"));
    resumed.show();
    expect(resumed.step() == 3 && resumed.seen().size() == 3 && resumed.broughtFrom() == QStringList { QStringLiteral("Firefox") } && resumed.connected() == QStringLiteral("fuzzel"),
        QStringLiteral("it goes on where it was left"));
    expect(resumed.complete() && !resumed.shouldAutoShow(), QStringLiteral("once finished it stays away"));

    // 6. Asked for again: from the start, and closing it halfway changes nothing
    resumed.close();
    resumed.show();
    expect(resumed.isOpen() && resumed.step() == 0 && resumed.seen().isEmpty(), QStringLiteral("shown again, it starts at the beginning"));
    resumed.saveProgress(2, { 1, 2 }, {}, {});
    OnboardingManager later(nullptr);
    later.setPathsForTesting(halfPath, tmp.filePath(QStringLiteral("none.toml")), tmp.filePath(QStringLiteral("none.json")));
    expect(later.isCompleted() && !later.shouldAutoShow(), QStringLiteral("a second look closed halfway doesn't come back by itself"));

    // What was set before stays on disk until it is finished, without bringing a second look back.
    resumed.keepBefore({ { QStringLiteral("ai"), QVariantMap { { QStringLiteral("on"), false } } } });
    expect(resumed.saveProgress(4, { 4 }, {}, {}), QStringLiteral("what was set before is saved"));
    later.reloadStateFromDisk();
    expect(later.isCompleted() && !later.shouldAutoShow() && later.before().value(QStringLiteral("ai")).toMap().contains(QStringLiteral("on")),
        QStringLiteral("what was set before outlives a closed second look"));
    resumed.complete();
    later.reloadStateFromDisk();
    expect(later.isCompleted() && later.before().isEmpty(), QStringLiteral("once finished, nothing is left to put back"));

    // An existing user without a record opens it: it is a second look, and leaves none.
    QString const nonePath = tmp.filePath(QStringLiteral("none/onboarding.json"));
    OnboardingManager existing(nullptr);
    existing.setPathsForTesting(nonePath, cfgPath, sessionPath);
    existing.show();
    existing.saveProgress(2, { 1, 2 }, {}, {});
    expect(existing.isAgain() && !QFileInfo::exists(nonePath) && !existing.shouldAutoShow(),
        QStringLiteral("an existing user's second look closed halfway doesn't come back either"));

    // 7. A damaged record is a finished one: better no welcome than one that keeps coming back
    writeFile(halfPath, "not json");
    OnboardingManager damaged(nullptr);
    damaged.setPathsForTesting(halfPath, cfgPath, sessionPath);
    expect(!damaged.shouldAutoShow(), QStringLiteral("a damaged record doesn't show the welcome to an existing user"));
}

}

int main(int argc, char* argv[])
{
    QTemporaryDir trustHome;
    if (!trustHome.isValid())
        return 2;
    qputenv("XDG_STATE_HOME", QFile::encodeName(trustHome.path()));
    QCoreApplication app(argc, argv);

    testBoostDomainValidationAndMatching();
    testBoostsManagerLoadingCapSymlinksAndStarterCreation();
    testVimHintLabelGenerator();
    testOnboardingPersistenceAndReadOnlyConfig();

    if (g_failures > 0) {
        std::cerr << "ravel-boosts-vim-tests FAILED (" << g_failures << " failure(s))\n";
        return 1;
    }
    std::cout << "ravel-boosts-vim-tests OK\n";
    return 0;
}
