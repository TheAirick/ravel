#include "config/ConfigTomlEditor.h"
#include "config/HostEnvironment.h"
#include "config/RavelConfig.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimer>

#include <cmath>
#include <functional>
#include <iostream>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

using Ravel::ConfigEditMap;
using Ravel::ConfigTomlEditor;
using Ravel::ConfigTomlValue;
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

bool writeTextFile(QString const& path, QByteArray const& bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return f.write(bytes) == bytes.size() && f.flush();
}

QByteArray readRawFile(QString const& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

void pumpEvents(int ms)
{
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

bool waitUntil(std::function<bool()> const& pred, int timeoutMs = 1500)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (pred())
            return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        ::usleep(10000);
    }
    return pred();
}

mode_t fileMode(QString const& path)
{
    struct stat st {};
    if (::stat(QFile::encodeName(path).constData(), &st) != 0)
        return 0;
    return st.st_mode & 07777;
}

void testEditorSurgicalUpsertAndComments()
{
    QString const original = QStringLiteral(
        "# Top comment\n"
        "[theme]\n"
        "  mode   =  \"dark\"  # user preference\n"
        "accent = \"#7AA2F7\"\n"
        "\n"
        "# Tabs section header comment\n"
        "[tabs]\n"
        "archive_after = \"12h\"\n"
        "\n"
        "[automation]\n"
        "enabled = false\n"
        "\n"
        "[workspaces]\n"
        "default_workspace = \"Work\"\n"
        "\n"
        "[keys]\n"
        "workspace_n = \"Alt+{n}\"\n"
        "\n"
        "[[custom_table]]\n"
        "mode = \"untouched\"\n");

    ConfigEditMap edits;
    edits.insert({ QStringLiteral("theme"), QStringLiteral("mode") },
        ConfigTomlValue::fromLiteral(QStringLiteral("\"light\"")));

    QString const updated = ConfigTomlEditor::apply(original, edits);
    QStringList const origLines = original.split(QLatin1Char('\n'));
    QStringList const newLines = updated.split(QLatin1Char('\n'));
    expect(origLines.size() == newLines.size(), QStringLiteral("upsert keeps exact line count"));
    int diffs = 0;
    for (qsizetype i = 0; i < origLines.size(); ++i) {
        if (origLines.at(i) != newLines.at(i))
            ++diffs;
    }
    expect(diffs == 1, QStringLiteral("upsert changes exactly 1 line"));
    expect(newLines.at(2) == QStringLiteral("  mode   =  \"light\"  # user preference"),
        QStringLiteral("upsert preserves indentation, '=' spacing, and trailing comment: got '%1'").arg(newLines.at(2)));
    expect(updated.contains(QStringLiteral("[[custom_table]]\nmode = \"untouched\"\n")),
        QStringLiteral("[[custom_table]] stays byte-identical"));
    expect(updated.contains(QStringLiteral("[automation]\nenabled = false\n")),
        QStringLiteral("[automation] stays byte-identical"));
    expect(updated.contains(QStringLiteral("[workspaces]\ndefault_workspace = \"Work\"\n")),
        QStringLiteral("[workspaces] stays byte-identical"));
    expect(updated.contains(QStringLiteral("[keys]\nworkspace_n = \"Alt+{n}\"\n")),
        QStringLiteral("[keys] workspace_n stays byte-identical"));

    // Insert into existing [theme] lands after its last key, before the blank line + # Tabs section header comment.
    ConfigEditMap insertEdits;
    insertEdits.insert({ QStringLiteral("theme"), QStringLiteral("glass_opacity") },
        ConfigTomlValue::fromLiteral(QStringLiteral("0.75")));
    QString const inserted = ConfigTomlEditor::apply(updated, insertEdits);
    expect(inserted.contains(QStringLiteral(
               "accent = \"#7AA2F7\"\n"
               "glass_opacity = 0.75\n"
               "\n"
               "# Tabs section header comment\n"
               "[tabs]\n")),
        QStringLiteral("insert into existing section lands before next section's leading comment block"));

    // Remove deletes only the key extent and leaves the section header.
    ConfigEditMap removeEdits;
    removeEdits.insert({ QStringLiteral("theme"), QStringLiteral("glass_opacity") }, ConfigTomlValue::remove());
    QString const removed = ConfigTomlEditor::apply(inserted, removeEdits);
    expect(removed == updated, QStringLiteral("remove restores exact text before insert"));
}

void testEditorCanonicalOrderAndArraysAndCrlf()
{
    // Canonical section ordering when creating multiple sections.
    ConfigEditMap edits;
    edits.insert({ QStringLiteral("fallback"), QStringLiteral("auto_redirect") },
        ConfigTomlValue::fromLiteral(QStringLiteral("false")));
    edits.insert({ QStringLiteral("chrome"), QStringLiteral("mode") },
        ConfigTomlValue::fromLiteral(QStringLiteral("\"none\"")));
    edits.insert({ QStringLiteral("theme"), QStringLiteral("mode") },
        ConfigTomlValue::fromLiteral(QStringLiteral("\"dark\"")));
    edits.insert({ QStringLiteral("media"), QStringLiteral("mpris") },
        ConfigTomlValue::fromLiteral(QStringLiteral("false")));

    QString const res = ConfigTomlEditor::apply(QString(), edits);
    qsizetype const idxChrome = res.indexOf(QStringLiteral("[chrome]"));
    qsizetype const idxTheme = res.indexOf(QStringLiteral("[theme]"));
    qsizetype const idxMedia = res.indexOf(QStringLiteral("[media]"));
    qsizetype const idxFallback = res.indexOf(QStringLiteral("[fallback]"));
    expect(idxChrome >= 0 && idxChrome < idxTheme && idxTheme < idxMedia && idxMedia < idxFallback,
        QStringLiteral("missing sections appended in canonical order"));

    // Multi-line domains stays multi-line on replacement.
    QString const multiOrig = QStringLiteral(
        "[fallback]\n"
        "domains = [\n"
        "    \"netflix.com\",\n"
        "    \"*.spotify.com\",\n"
        "]\n");
    ConfigEditMap multiEdit;
    multiEdit.insert({ QStringLiteral("fallback"), QStringLiteral("domains") },
        ConfigTomlValue::fromStringArray({ QStringLiteral("netflix.com") }));
    QString const multiUpdated = ConfigTomlEditor::apply(multiOrig, multiEdit);
    expect(multiUpdated == QStringLiteral(
               "[fallback]\n"
               "domains = [\n"
               "    \"netflix.com\",\n"
               "]\n"),
        QStringLiteral("multi-line array keeps multi-line style: got '%1'").arg(multiUpdated));

    // Single-line array > 80 chars becomes multi-line.
    QString const singleOrig = QStringLiteral("[fallback]\ndomains = [\"a.example.com\"]\n");
    ConfigEditMap longArrayEdit;
    longArrayEdit.insert({ QStringLiteral("fallback"), QStringLiteral("domains") },
        ConfigTomlValue::fromStringArray({
            QStringLiteral("streaming-one.example.com"),
            QStringLiteral("streaming-two.example.com"),
            QStringLiteral("streaming-three.example.com"),
        }));
    QString const longUpdated = ConfigTomlEditor::apply(singleOrig, longArrayEdit);
    expect(longUpdated.contains(QStringLiteral("domains = [\n    \"streaming-one.example.com\",\n")),
        QStringLiteral("single-line array over 80 chars turns multi-line"));

    // CRLF files stay CRLF; missing final newline stays consistent.
    QString const crlfOrig = QStringLiteral("[theme]\r\nmode = \"dark\"");
    ConfigEditMap crlfEdit;
    crlfEdit.insert({ QStringLiteral("theme"), QStringLiteral("mode") },
        ConfigTomlValue::fromLiteral(QStringLiteral("\"light\"")));
    QString const crlfOut = ConfigTomlEditor::apply(crlfOrig, crlfEdit);
    expect(crlfOut == QStringLiteral("[theme]\r\nmode = \"light\""),
        QStringLiteral("CRLF and missing final newline preserved"));
}

void testGoldenFixtureParity()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid for golden fixture"));
    QString const cfgPath = tmp.filePath(QStringLiteral("sub/config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("sub/theme.toml"));

    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);

    cfg.setChromeMode(QStringLiteral("none"));
    cfg.setDensity(QStringLiteral("compact"));
    cfg.setNewTabPosition(QStringLiteral("top"));
    cfg.setSidebarSide(QStringLiteral("right"));
    cfg.setStackPopoverTrigger(QStringLiteral("hover"));
    cfg.setWindowControls(QStringLiteral("left"));
    cfg.setGlassMode(QStringLiteral("on"));
    cfg.setWindowInset(8);
    cfg.setWindowRadius(14);
    cfg.setThemeAccent(QStringLiteral("#BB9AF7"));
    cfg.setThemeGlassOpacity(0.72);
    cfg.setThemeGlassTint(QStringLiteral("#161B26"));
    cfg.setThemeMode(QStringLiteral("light"));
    cfg.setAppIcon(QStringLiteral("slate"));
    cfg.setAppIconDesktop(false);
    cfg.setSearchEngine(QStringLiteral("kagi"));
    expect(cfg.setSearchCustomUrl(QStringLiteral("https://kagi.com/search?q=%s")),
        QStringLiteral("valid custom search URL accepted"));
    cfg.setArchiveAfter(QStringLiteral("24h"));
    cfg.setCloseButtonBehavior(QStringLiteral("close"));
    cfg.setCollapsedGroupShows(QStringLiteral("active-and-loaded"));
    cfg.setEssentialGlow(QStringLiteral("workspace"));
    cfg.setTabHoverCards(false);
    cfg.setInheritFolder(false);
    cfg.setLinkOpenPosition(QStringLiteral("top"));
    cfg.setShowCloseOnActive(true);
    cfg.setLifecycleEnabled(false);
    cfg.setLifecycleFreezeAfter(QStringLiteral("5m"));
    cfg.setLifecycleDiscardAfter(QStringLiteral("1h"));
    cfg.setLifecyclePsiDiscard(false);
    cfg.setLifecyclePsiLevel(QStringLiteral("full"));
    cfg.setLifecyclePsiStallMs(250);
    cfg.setLifecycleExemptPinned(false);
    cfg.setLifecycleExemptAudio(false);
    cfg.setPaletteEnabled(true);
    cfg.setPaletteEnabled(false);
    cfg.setPaletteProvider(QStringLiteral("runic"));
    cfg.setPaletteDisableBuiltinWhenExternal(false);
    cfg.setPaletteShortcut(QStringLiteral("Ctrl+Space"));
    cfg.setActionsEnabled(false);
    cfg.setActionDisabled(QStringLiteral("builtin:play-mpv"), true);
    cfg.setCredentialsEnabled(false);
    cfg.setCredentialsProvider(QStringLiteral("1password"));
    cfg.setCredentialsInlinePopup(false);
    cfg.setCredentialsFillTotp(false);
    cfg.setMotionMode(QStringLiteral("reduced"));
    cfg.setMotionBounce(QStringLiteral("playful"));
    cfg.setMediaAutoPip(false);
    cfg.setMediaMiniPlayer(false);
    cfg.setMediaMpris(false);
    cfg.setPeekEnabled(false);
    cfg.setPeekOpenExternalLinks(false);
    cfg.setFallbackAutoRedirect(false);
    cfg.setFallbackBrowser(QStringLiteral("ardia-nightly.desktop"));
    cfg.setFallbackDomainEnabled(QStringLiteral("netflix.com"), true);
    cfg.setFallbackDomainEnabled(QStringLiteral("*.spotify.com"), true);
    cfg.setBoostsEnabled(false);
    cfg.setBoostsAllowJs(true);
    cfg.setBoostDomainDisabled(QStringLiteral("news.ycombinator.com"), true);
    cfg.setVimEnabled(false);
    expect(cfg.setVimHintChars(QStringLiteral("JFKDLS")), QStringLiteral("valid vim.hint_chars accepted"));
    cfg.setReaderTheme(QStringLiteral("sepia"));
    cfg.setReaderFont(QStringLiteral("mono"));
    cfg.setReaderFontSize(21);
    cfg.setReaderMaxWidth(800);
    cfg.setReaderLineHeight(1.8);
    cfg.setSpaceAutomationTrust(QStringLiteral("automation"), QStringLiteral("read-only"));
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("automation"), true);
    cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("netflix.com"));
    cfg.addSpaceAutomationDomain(QStringLiteral("automation"), QStringLiteral("youtube.com"));
    cfg.flushPendingWrites();

    QString const written = QString::fromUtf8(readRawFile(cfgPath));
    QString const fixturePath = QStringLiteral(RAVEL_REPO_ROOT_DIR)
        + QStringLiteral("/crates/ravel-ipc/tests/fixtures/settings_written.toml");
    QString const fixture = QString::fromUtf8(readRawFile(fixturePath));
    expect(!fixture.isEmpty(), QStringLiteral("golden fixture exists and is non-empty"));
    expect(written == fixture,
        QStringLiteral("writer output matches settings_written.toml byte-for-byte.\nGot:\n%1\nExpected:\n%2")
            .arg(written, fixture));

    // New directory gets 0700 and new file gets 0600.
    expect(fileMode(tmp.filePath(QStringLiteral("sub"))) == 0700,
        QStringLiteral("newly created config dir gets mode 0700 (got %1)")
            .arg(fileMode(tmp.filePath(QStringLiteral("sub"))), 0, 8));
    expect(fileMode(cfgPath) == 0600,
        QStringLiteral("newly created config file gets mode 0600 (got %1)").arg(fileMode(cfgPath), 0, 8));

    // Re-parse golden fixture cleanly with C++ parser.
    RavelConfig parsed(false);
    expect(parsed.loadFromTomlStrings(fixture), QStringLiteral("C++ parses settings_written.toml cleanly"));
    expect(parsed.chromeMode() == QStringLiteral("none"), QStringLiteral("golden chromeMode"));
    expect(parsed.density() == QStringLiteral("compact"), QStringLiteral("golden density"));
    expect(parsed.themeMode() == QStringLiteral("light"), QStringLiteral("golden themeMode"));
    expect(parsed.appIcon() == QStringLiteral("slate"), QStringLiteral("golden appIcon"));
    expect(!parsed.appIconDesktop(), QStringLiteral("golden appIconDesktop"));
    expect(parsed.searchEngine() == QStringLiteral("kagi"), QStringLiteral("golden searchEngine"));
    expect(parsed.searchCustomUrl() == QStringLiteral("https://kagi.com/search?q=%s"), QStringLiteral("golden searchCustomUrl"));
    expect(parsed.searchEngineDisplayName() == QStringLiteral("Kagi"), QStringLiteral("golden searchEngineDisplayName"));
    expect(parsed.fallbackBrowser() == QStringLiteral("ardia-nightly.desktop"), QStringLiteral("golden fallbackBrowser"));
    expect(parsed.motionMode() == QStringLiteral("reduced"), QStringLiteral("golden motionMode"));
    expect(parsed.motionBounce() == QStringLiteral("playful"), QStringLiteral("golden motionBounce"));
    expect(!parsed.lifecycleEnabled(), QStringLiteral("golden lifecycleEnabled"));
    expect(parsed.lifecycleFreezeAfter() == QStringLiteral("5m"), QStringLiteral("golden lifecycleFreezeAfter"));
    expect(parsed.lifecycleDiscardAfter() == QStringLiteral("1h"), QStringLiteral("golden lifecycleDiscardAfter"));
    expect(!parsed.lifecyclePsiDiscard(), QStringLiteral("golden lifecyclePsiDiscard"));
    expect(parsed.lifecyclePsiLevel() == QStringLiteral("full"), QStringLiteral("golden lifecyclePsiLevel"));
    expect(parsed.lifecyclePsiStallMs() == 250, QStringLiteral("golden lifecyclePsiStallMs"));
    expect(!parsed.lifecycleExemptPinned(), QStringLiteral("golden lifecycleExemptPinned"));
    expect(!parsed.lifecycleExemptAudio(), QStringLiteral("golden lifecycleExemptAudio"));
    expect(!parsed.paletteEnabled(), QStringLiteral("golden paletteEnabled"));
    expect(parsed.paletteProvider() == QStringLiteral("runic"), QStringLiteral("golden paletteProvider"));
    expect(!parsed.paletteDisableBuiltinWhenExternal(), QStringLiteral("golden paletteDisableBuiltinWhenExternal"));
    expect(parsed.paletteShortcut() == QStringLiteral("Ctrl+Space"), QStringLiteral("golden paletteShortcut"));
    expect(parsed.effectivePaletteProvider() == QStringLiteral("runic"), QStringLiteral("golden effectivePaletteProvider"));
    expect(parsed.builtinPaletteActive(), QStringLiteral("golden builtinPaletteActive when disable_builtin=false"));
    expect(!parsed.actionsEnabled(), QStringLiteral("golden actionsEnabled"));
    expect(parsed.actionsDisabled() == QStringList { QStringLiteral("builtin:play-mpv") }, QStringLiteral("golden actionsDisabled"));
    expect(parsed.isActionDisabled(QStringLiteral("builtin:play-mpv")), QStringLiteral("golden isActionDisabled"));
    expect(!parsed.credentialsEnabled(), QStringLiteral("golden credentialsEnabled"));
    expect(parsed.credentialsProvider() == QStringLiteral("1password"), QStringLiteral("golden credentialsProvider"));
    expect(!parsed.credentialsInlinePopup(), QStringLiteral("golden credentialsInlinePopup"));
    expect(!parsed.credentialsFillTotp(), QStringLiteral("golden credentialsFillTotp"));
    expect(!parsed.boostsEnabled(), QStringLiteral("golden boostsEnabled"));
    expect(parsed.boostsAllowJs(), QStringLiteral("golden boostsAllowJs"));
    expect(parsed.boostsDisabledDomains() == QStringList { QStringLiteral("news.ycombinator.com") }, QStringLiteral("golden boostsDisabledDomains"));
    expect(!parsed.vimEnabled(), QStringLiteral("golden vimEnabled"));
    expect(parsed.vimHintChars() == QStringLiteral("jfkdls"), QStringLiteral("golden vimHintChars"));
    expect(parsed.readerTheme() == QStringLiteral("sepia"), QStringLiteral("golden readerTheme"));
    expect(parsed.readerFont() == QStringLiteral("mono"), QStringLiteral("golden readerFont"));
    expect(parsed.readerFontSize() == 21, QStringLiteral("golden readerFontSize"));
    expect(parsed.readerMaxWidth() == 800, QStringLiteral("golden readerMaxWidth"));
    expect(std::abs(parsed.readerLineHeight() - 1.80) < 1e-6, QStringLiteral("golden readerLineHeight"));
    expect(!parsed.automationEnabled(), QStringLiteral("golden automationEnabled remains false by default"));
    expect(parsed.spaceAutomationTrust(QStringLiteral("automation")) == QStringLiteral("read-only"), QStringLiteral("golden space automation trust"));
    expect(parsed.spaceAutomationAllowAuth(QStringLiteral("automation")), QStringLiteral("golden space allow_agent_auth"));
    expect(!parsed.spaceAutomationEffectiveAuthAllowed(QStringLiteral("automation")),
        QStringLiteral("golden effective auth stays false while global automation.enabled is false"));
    expect(parsed.spaceAutomationAllowedDomains(QStringLiteral("automation"))
            == QStringList { QStringLiteral("netflix.com"), QStringLiteral("youtube.com") },
        QStringLiteral("golden space allowed_domains"));

    // Verify derived effectivePaletteProvider & builtinPaletteActive rules.
    RavelConfig derived(false);
    expect(!derived.paletteEnabled(), QStringLiteral("launcher access defaults to off"));
    expect(derived.paletteProvider() == QStringLiteral("builtin"), QStringLiteral("default paletteProvider is builtin"));
    expect(derived.paletteDisableBuiltinWhenExternal(), QStringLiteral("default disable_builtin_when_external is true"));
    expect(derived.paletteShortcut() == QStringLiteral("Ctrl+K"), QStringLiteral("default paletteShortcut is Ctrl+K"));
    expect(derived.effectivePaletteProvider() == QStringLiteral("builtin"), QStringLiteral("default effective provider is builtin"));
    expect(derived.builtinPaletteActive(), QStringLiteral("default builtinPaletteActive is true"));

    derived.setPaletteProvider(QStringLiteral("runic"));
    expect(derived.effectivePaletteProvider() == QStringLiteral("runic"), QStringLiteral("explicit runic effective provider"));
    // RAV-57 M5: palette.sock doesn't depend on automation, so this holds with automation off.
    expect(!derived.automationEnabled(), QStringLiteral("automation is off by default"));
    expect(!derived.builtinPaletteActive(), QStringLiteral("builtin auto-disables when external + disable_builtin_when_external=true"));

    derived.setPaletteDisableBuiltinWhenExternal(false);
    expect(derived.builtinPaletteActive(), QStringLiteral("builtin stays active when disable_builtin_when_external=false"));

    derived.setPaletteProvider(QStringLiteral("none"));
    expect(!derived.builtinPaletteActive(), QStringLiteral("builtin disabled when provider=none"));

    derived.setPaletteDisableBuiltinWhenExternal(true);
    derived.setPaletteProvider(QStringLiteral("auto"));
    expect(derived.effectivePaletteProvider() == QStringLiteral("builtin"), QStringLiteral("auto without detected launcher resolves to builtin"));
    expect(derived.builtinPaletteActive(), QStringLiteral("auto->builtin keeps builtin active"));

    derived.setTopDetectedPaletteLauncher(QStringLiteral("walker"));
    expect(derived.effectivePaletteProvider() == QStringLiteral("walker"), QStringLiteral("auto with detected walker resolves to walker"));
    expect(!derived.builtinPaletteActive(), QStringLiteral("auto->walker disables builtin when disable_builtin_when_external=true"));
}

void testEscapingAndTableDrivenSetters()
{
    QTemporaryDir tmp;
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));

    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);

    // Escaping: browser command with quotes and backslashes round-trips; control chars rejected.
    QString const complexCmd = QStringLiteral("my-browser --arg=\"a\\b\"");
    cfg.setFallbackBrowser(complexCmd);
    cfg.flushPendingWrites();
    RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    expect(reloaded.lastConfigValid(), QStringLiteral("escaped browser command parses cleanly"));
    expect(reloaded.fallbackBrowser() == complexCmd, QStringLiteral("escaped browser command round-trips"));

    cfg.setFallbackBrowser(QStringLiteral("bad\ncmd"));
    expect(cfg.fallbackBrowser() == complexCmd, QStringLiteral("control chars rejected by setFallbackBrowser"));

    struct SetterCase {
        QString name;
        std::function<void(RavelConfig&)> invalidCall;
        std::function<void(RavelConfig&)> validCall;
        QString expectedSection;
        QString expectedLine;
    };

    QVector<SetterCase> const cases = {
        { QStringLiteral("chrome.mode"),
            [](RavelConfig& c) { c.setChromeMode(QStringLiteral("bogus")); },
            [](RavelConfig& c) { c.setChromeMode(QStringLiteral("none")); },
            QStringLiteral("[chrome]"), QStringLiteral("mode = \"none\"") },
        { QStringLiteral("sidebar.density"),
            [](RavelConfig& c) { c.setDensity(QStringLiteral("huge")); },
            [](RavelConfig& c) { c.setDensity(QStringLiteral("comfortable")); },
            QStringLiteral("[sidebar]"), QStringLiteral("density = \"comfortable\"") },
        { QStringLiteral("sidebar.side"),
            [](RavelConfig& c) { c.setSidebarSide(QStringLiteral("top")); },
            [](RavelConfig& c) { c.setSidebarSide(QStringLiteral("right")); },
            QStringLiteral("[sidebar]"), QStringLiteral("side = \"right\"") },
        { QStringLiteral("sidebar.new_tab_position"),
            [](RavelConfig& c) { c.setNewTabPosition(QStringLiteral("middle")); },
            [](RavelConfig& c) { c.setNewTabPosition(QStringLiteral("top")); },
            QStringLiteral("[sidebar]"), QStringLiteral("new_tab_position = \"top\"") },
        { QStringLiteral("sidebar.stack_popover_trigger"),
            [](RavelConfig& c) { c.setStackPopoverTrigger(QStringLiteral("drag")); },
            [](RavelConfig& c) { c.setStackPopoverTrigger(QStringLiteral("hover")); },
            QStringLiteral("[sidebar]"), QStringLiteral("stack_popover_trigger = \"hover\"") },
        { QStringLiteral("window.glass"),
            [](RavelConfig& c) { c.setGlassMode(QStringLiteral("blur")); },
            [](RavelConfig& c) { c.setGlassMode(QStringLiteral("off")); },
            QStringLiteral("[window]"), QStringLiteral("glass = \"off\"") },
        { QStringLiteral("window.controls"),
            [](RavelConfig& c) { c.setWindowControls(QStringLiteral("both")); },
            [](RavelConfig& c) { c.setWindowControls(QStringLiteral("right")); },
            QStringLiteral("[window]"), QStringLiteral("controls = \"right\"") },
        { QStringLiteral("window.inset"),
            [](RavelConfig& c) { c.setWindowInset(99); },
            [](RavelConfig& c) { c.setWindowInset(12); },
            QStringLiteral("[window]"), QStringLiteral("inset = 12") },
        { QStringLiteral("window.radius"),
            [](RavelConfig& c) { c.setWindowRadius(-1); },
            [](RavelConfig& c) { c.setWindowRadius(16); },
            QStringLiteral("[window]"), QStringLiteral("radius = 16") },
        { QStringLiteral("theme.mode"),
            [](RavelConfig& c) { c.setThemeMode(QStringLiteral("sepia")); },
            [](RavelConfig& c) { c.setThemeMode(QStringLiteral("dark")); },
            QStringLiteral("[theme]"), QStringLiteral("mode = \"dark\"") },
        { QStringLiteral("theme.accent"),
            [](RavelConfig& c) { c.setThemeAccent(QStringLiteral("#fff")); },
            [](RavelConfig& c) { c.setThemeAccent(QStringLiteral("#9ECE6A")); },
            QStringLiteral("[theme]"), QStringLiteral("accent = \"#9ECE6A\"") },
        { QStringLiteral("theme.glass_opacity"),
            [](RavelConfig& c) { c.setThemeGlassOpacity(1.5); },
            [](RavelConfig& c) { c.setThemeGlassOpacity(0.65); },
            QStringLiteral("[theme]"), QStringLiteral("glass_opacity = 0.65") },
        { QStringLiteral("theme.glass_tint"),
            [](RavelConfig& c) { c.setThemeGlassTint(QStringLiteral("red")); },
            [](RavelConfig& c) { c.setThemeGlassTint(QStringLiteral("#211A26")); },
            QStringLiteral("[theme]"), QStringLiteral("glass_tint = \"#211A26\"") },
        { QStringLiteral("tabs.essential_glow"),
            [](RavelConfig& c) { c.setEssentialGlow(QStringLiteral("neon")); },
            [](RavelConfig& c) { c.setEssentialGlow(QStringLiteral("os-theme")); },
            QStringLiteral("[tabs]"), QStringLiteral("essential_glow = \"os-theme\"") },
        { QStringLiteral("tabs.close_button_behavior"),
            [](RavelConfig& c) { c.setCloseButtonBehavior(QStringLiteral("hide")); },
            [](RavelConfig& c) { c.setCloseButtonBehavior(QStringLiteral("close")); },
            QStringLiteral("[tabs]"), QStringLiteral("close_button_behavior = \"close\"") },
        { QStringLiteral("tabs.show_close_on_active"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setShowCloseOnActive(true); },
            QStringLiteral("[tabs]"), QStringLiteral("show_close_on_active = true") },
        { QStringLiteral("tabs.link_open_position"),
            [](RavelConfig& c) { c.setLinkOpenPosition(QStringLiteral("next")); },
            [](RavelConfig& c) { c.setLinkOpenPosition(QStringLiteral("bottom")); },
            QStringLiteral("[tabs]"), QStringLiteral("link_open_position = \"bottom\"") },
        { QStringLiteral("tabs.switch_on_middle_click"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setSwitchOnMiddleClick(true); },
            QStringLiteral("[tabs]"), QStringLiteral("switch_on_middle_click = true") },
        { QStringLiteral("tabs.inherit_folder"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setInheritFolder(false); },
            QStringLiteral("[tabs]"), QStringLiteral("inherit_folder = false") },
        { QStringLiteral("tabs.hover_cards"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setTabHoverCards(false); },
            QStringLiteral("[tabs]"), QStringLiteral("hover_cards = false") },
        { QStringLiteral("tabs.new_tab_page"),
            [](RavelConfig& c) { c.setNewTabPage(QStringLiteral("clock")); },
            [](RavelConfig& c) { c.setNewTabPage(QStringLiteral("website")); },
            QStringLiteral("[tabs]"), QStringLiteral("new_tab_page = \"website\"") },
        { QStringLiteral("tabs.new_tab_url"),
            [](RavelConfig& c) { c.setNewTabUrl(QStringLiteral("javascript:alert(1)")); },
            [](RavelConfig& c) { c.setNewTabUrl(QStringLiteral("kagi.com")); },
            QStringLiteral("[tabs]"), QStringLiteral("new_tab_url = \"https://kagi.com\"") },
        { QStringLiteral("tabs.start_page_layout"),
            [](RavelConfig& c) { c.setStartPageLayout(QStringLiteral("grid")); },
            [](RavelConfig& c) { c.setStartPageLayout(QStringLiteral("search-only")); },
            QStringLiteral("[tabs]"), QStringLiteral("start_page_layout = \"search-only\"") },
        { QStringLiteral("tabs.start_page_shortcut_labels"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setStartPageShortcutLabels(true); },
            QStringLiteral("[tabs]"), QStringLiteral("start_page_shortcut_labels = true") },
        { QStringLiteral("tabs.start_page_shortcuts"),
            [](RavelConfig& c) { c.setStartPageShortcuts(QStringLiteral("none")); },
            [](RavelConfig& c) { c.setStartPageShortcuts(QStringLiteral("both")); },
            QStringLiteral("[tabs]"), QStringLiteral("start_page_shortcuts = \"both\"") },
        { QStringLiteral("tabs.archive_after"),
            [](RavelConfig& c) { c.setArchiveAfter(QStringLiteral("2h")); },
            [](RavelConfig& c) { c.setArchiveAfter(QStringLiteral("7d")); },
            QStringLiteral("[tabs]"), QStringLiteral("archive_after = \"7d\"") },
        { QStringLiteral("tabs.collapsed_group_shows"),
            [](RavelConfig& c) { c.setCollapsedGroupShows(QStringLiteral("all")); },
            [](RavelConfig& c) { c.setCollapsedGroupShows(QStringLiteral("none")); },
            QStringLiteral("[tabs]"), QStringLiteral("collapsed_group_shows = \"none\"") },
        { QStringLiteral("lifecycle.enabled"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setLifecycleEnabled(false); },
            QStringLiteral("[lifecycle]"), QStringLiteral("enabled = false") },
        { QStringLiteral("lifecycle.freeze_after"),
            [](RavelConfig& c) { c.setLifecycleFreezeAfter(QStringLiteral("90s")); },
            [](RavelConfig& c) { c.setLifecycleFreezeAfter(QStringLiteral("10m")); },
            QStringLiteral("[lifecycle]"), QStringLiteral("freeze_after = \"10m\"") },
        { QStringLiteral("lifecycle.discard_after"),
            [](RavelConfig& c) { c.setLifecycleDiscardAfter(QStringLiteral("10m")); },
            [](RavelConfig& c) { c.setLifecycleDiscardAfter(QStringLiteral("2h")); },
            QStringLiteral("[lifecycle]"), QStringLiteral("discard_after = \"2h\"") },
        { QStringLiteral("lifecycle.psi_discard"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setLifecyclePsiDiscard(false); },
            QStringLiteral("[lifecycle]"), QStringLiteral("psi_discard = false") },
        { QStringLiteral("lifecycle.psi_level"),
            [](RavelConfig& c) { c.setLifecyclePsiLevel(QStringLiteral("all")); },
            [](RavelConfig& c) { c.setLifecyclePsiLevel(QStringLiteral("full")); },
            QStringLiteral("[lifecycle]"), QStringLiteral("psi_level = \"full\"") },
        { QStringLiteral("lifecycle.psi_stall_ms"),
            [](RavelConfig& c) { c.setLifecyclePsiStallMs(10); },
            [](RavelConfig& c) { c.setLifecyclePsiStallMs(180); },
            QStringLiteral("[lifecycle]"), QStringLiteral("psi_stall_ms = 180") },
        { QStringLiteral("lifecycle.exempt_pinned"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setLifecycleExemptPinned(false); },
            QStringLiteral("[lifecycle]"), QStringLiteral("exempt_pinned = false") },
        { QStringLiteral("lifecycle.exempt_audio"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setLifecycleExemptAudio(false); },
            QStringLiteral("[lifecycle]"), QStringLiteral("exempt_audio = false") },
        { QStringLiteral("lifecycle.memory_budget"),
            [](RavelConfig& c) { c.setLifecycleMemoryBudget(QStringLiteral("128mb")); },
            [](RavelConfig& c) { c.setLifecycleMemoryBudget(QStringLiteral("3gb")); },
            QStringLiteral("[lifecycle]"), QStringLiteral("memory_budget = \"3gb\"") },
        { QStringLiteral("palette.enabled"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setPaletteEnabled(true); },
            QStringLiteral("[palette]"), QStringLiteral("enabled = true") },
        { QStringLiteral("palette.provider"),
            [](RavelConfig& c) { c.setPaletteProvider(QStringLiteral("dmenu")); },
            [](RavelConfig& c) { c.setPaletteProvider(QStringLiteral("fuzzel")); },
            QStringLiteral("[palette]"), QStringLiteral("provider = \"fuzzel\"") },
        { QStringLiteral("palette.disable_builtin_when_external"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setPaletteDisableBuiltinWhenExternal(false); },
            QStringLiteral("[palette]"), QStringLiteral("disable_builtin_when_external = false") },
        { QStringLiteral("palette.shortcut"),
            [](RavelConfig& c) { c.setPaletteShortcut(QStringLiteral("  ")); },
            [](RavelConfig& c) { c.setPaletteShortcut(QStringLiteral("Ctrl+P")); },
            QStringLiteral("[palette]"), QStringLiteral("shortcut = \"Ctrl+P\"") },
        { QStringLiteral("actions.enabled"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setActionsEnabled(false); },
            QStringLiteral("[actions]"), QStringLiteral("enabled = false") },
        { QStringLiteral("actions.disabled"),
            [](RavelConfig& c) { c.setActionDisabled(QStringLiteral("  \n"), true); },
            [](RavelConfig& c) { c.setActionDisabled(QStringLiteral("builtin:play-mpv"), true); },
            QStringLiteral("[actions]"), QStringLiteral("disabled = [\"builtin:play-mpv\"]") },
        { QStringLiteral("motion.mode"),
            [](RavelConfig& c) { c.setMotionMode(QStringLiteral("fast")); },
            [](RavelConfig& c) { c.setMotionMode(QStringLiteral("reduced")); },
            QStringLiteral("[motion]"), QStringLiteral("mode = \"reduced\"") },
        { QStringLiteral("scrolling.smooth"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setScrollingSmooth(false); },
            QStringLiteral("[scrolling]"), QStringLiteral("smooth = false") },
        { QStringLiteral("media.auto_pip"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setMediaAutoPip(false); },
            QStringLiteral("[media]"), QStringLiteral("auto_pip = false") },
        { QStringLiteral("media.mini_player"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setMediaMiniPlayer(false); },
            QStringLiteral("[media]"), QStringLiteral("mini_player = false") },
        { QStringLiteral("media.mpris"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setMediaMpris(false); },
            QStringLiteral("[media]"), QStringLiteral("mpris = false") },
        { QStringLiteral("peek.enabled"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setPeekEnabled(false); },
            QStringLiteral("[peek]"), QStringLiteral("enabled = false") },
        { QStringLiteral("peek.open_external_links_in_peek"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setPeekOpenExternalLinks(false); },
            QStringLiteral("[peek]"), QStringLiteral("open_external_links_in_peek = false") },
        { QStringLiteral("peek.new_tab_links"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setPeekNewTabLinks(false); },
            QStringLiteral("[peek]"), QStringLiteral("new_tab_links = false") },
        { QStringLiteral("peek.pinned_links"),
            [](RavelConfig& c) { c.setPeekPinnedLinks(QStringLiteral("bogus")); },
            [](RavelConfig& c) { c.setPeekPinnedLinks(QStringLiteral("normal")); },
            QStringLiteral("[peek]"), QStringLiteral("pinned_links = \"normal\"") },
        { QStringLiteral("peek.tab_links"),
            [](RavelConfig& c) { c.setPeekTabLinks(QStringLiteral("bogus")); },
            [](RavelConfig& c) { c.setPeekTabLinks(QStringLiteral("peek")); },
            QStringLiteral("[peek]"), QStringLiteral("tab_links = \"peek\"") },
        { QStringLiteral("fallback.browser"),
            [](RavelConfig& c) { c.setFallbackBrowser(QStringLiteral("   ")); },
            [](RavelConfig& c) { c.setFallbackBrowser(QStringLiteral("helium")); },
            QStringLiteral("[fallback]"), QStringLiteral("browser = \"helium\"") },
        { QStringLiteral("fallback.auto_redirect"),
            [](RavelConfig&) {},
            [](RavelConfig& c) { c.setFallbackAutoRedirect(false); },
            QStringLiteral("[fallback]"), QStringLiteral("auto_redirect = false") },
    };

    for (auto const& tc : cases) {
        QTemporaryDir caseDir;
        QString const p = caseDir.filePath(QStringLiteral("config.toml"));
        RavelConfig c(false);
        c.loadFromPaths(p, caseDir.filePath(QStringLiteral("theme.toml")), false);
        c.setPersistenceEnabled(true);

        tc.invalidCall(c);
        c.flushPendingWrites();
        expect(!QFileInfo::exists(p), QStringLiteral("%1: invalid call must not write file").arg(tc.name));

        tc.validCall(c);
        c.flushPendingWrites();
        QString const text = QString::fromUtf8(readRawFile(p));
        expect(text.contains(tc.expectedSection) && text.contains(tc.expectedLine),
            QStringLiteral("%1: expected '%2' / '%3' in:\n%4").arg(tc.name, tc.expectedSection, tc.expectedLine, text));

        RavelConfig verify(false);
        expect(verify.loadFromTomlStrings(text), QStringLiteral("%1: written TOML parses cleanly").arg(tc.name));
    }

    // removeFallbackDomain exact-match test.
    QTemporaryDir domDir;
    QString const domPath = domDir.filePath(QStringLiteral("config.toml"));
    RavelConfig dc(false);
    dc.loadFromPaths(domPath, domDir.filePath(QStringLiteral("theme.toml")), false);
    dc.setPersistenceEnabled(true);
    expect(dc.setFallbackDomainEnabled(QStringLiteral("netflix.com"), true), QStringLiteral("add netflix.com"));
    expect(dc.setFallbackDomainEnabled(QStringLiteral("*.netflix.com"), true), QStringLiteral("add *.netflix.com"));
    expect(dc.removeFallbackDomain(QStringLiteral("netflix.com")), QStringLiteral("remove exact netflix.com"));
    expect(dc.fallbackDomains() == QStringList { QStringLiteral("*.netflix.com") },
        QStringLiteral("removeFallbackDomain only removes exact pattern, leaving wildcard"));
    dc.flushPendingWrites();
    expect(QString::fromUtf8(readRawFile(domPath)).contains(QStringLiteral("domains = [\"*.netflix.com\"]")),
        QStringLiteral("removeFallbackDomain persists updated array"));

    // Keep setFallbackDomainEnabled strictly on normalizeFallbackDomainPattern:
    // single-label intranet hosts and exact www.<host> subdomains must work without widening.
    expect(dc.setFallbackDomainEnabled(QStringLiteral("intranet"), true),
        QStringLiteral("setFallbackDomainEnabled accepts single-label intranet host"));
    expect(dc.setFallbackDomainEnabled(QStringLiteral("www.example.net"), true),
        QStringLiteral("setFallbackDomainEnabled accepts exact www.example.net without widening"));
    expect(dc.fallbackDomains()
            == QStringList { QStringLiteral("*.netflix.com"), QStringLiteral("intranet"), QStringLiteral("www.example.net") },
        QStringLiteral("fallbackDomains preserves exact intranet and www.example.net entries"));
    expect(dc.setFallbackDomainEnabled(QStringLiteral("intranet"), false),
        QStringLiteral("setFallbackDomainEnabled disables single-label intranet host"));
    expect(dc.setFallbackDomainEnabled(QStringLiteral("www.example.net"), false),
        QStringLiteral("setFallbackDomainEnabled disables exact www.example.net"));
    expect(dc.fallbackDomains() == QStringList { QStringLiteral("*.netflix.com") },
        QStringLiteral("fallbackDomains restored after disabling intranet and www.example.net"));
}

void testAtomicPermissionsSymlinksFifoAndOversize()
{
    QTemporaryDir tmp;

    // 1. The private state writer restricts a previously world-readable file.
    QString const p644 = tmp.filePath(QStringLiteral("c644.toml"));
    expect(writeTextFile(p644, "[theme]\nmode = \"dark\"\n"), QStringLiteral("seed 0644 file"));
    ::chmod(QFile::encodeName(p644).constData(), 0644);
    RavelConfig c1(false);
    c1.loadFromPaths(p644, tmp.filePath(QStringLiteral("t.toml")), false);
    c1.setPersistenceEnabled(true);
    c1.setThemeMode(QStringLiteral("light"));
    c1.flushPendingWrites();
    expect(fileMode(p644) == 0600, QStringLiteral("settings writes restrict access to the owner"));

    // 2. Symlink to writable target updates target and preserves symlink.
    QString const targetW = tmp.filePath(QStringLiteral("dotfile.toml"));
    QString const linkW = tmp.filePath(QStringLiteral("link_w.toml"));
    expect(writeTextFile(targetW, "[theme]\nmode = \"dark\"\n"), QStringLiteral("seed writable dotfile"));
    expect(QFile::link(targetW, linkW), QStringLiteral("create writable symlink"));
    RavelConfig c2(false);
    c2.loadFromPaths(linkW, tmp.filePath(QStringLiteral("t.toml")), false);
    c2.setPersistenceEnabled(true);
    c2.setThemeMode(QStringLiteral("light"));
    c2.flushPendingWrites();
    expect(QFileInfo(linkW).isSymLink(), QStringLiteral("writable symlink stays a symlink"));
    expect(QString::fromUtf8(readRawFile(targetW)).contains(QStringLiteral("mode = \"light\"")),
        QStringLiteral("writable symlink target updated"));

    // 3. Symlink to read-only target -> session-only, nothing written.
    QString const targetRo = tmp.filePath(QStringLiteral("nixstore.toml"));
    QString const linkRo = tmp.filePath(QStringLiteral("link_ro.toml"));
    expect(writeTextFile(targetRo, "[theme]\nmode = \"dark\"\n"), QStringLiteral("seed read-only target"));
    ::chmod(QFile::encodeName(targetRo).constData(), 0444);
    expect(QFile::link(targetRo, linkRo), QStringLiteral("create read-only symlink"));
    RavelConfig c3(false);
    c3.loadFromPaths(linkRo, tmp.filePath(QStringLiteral("t.toml")), false);
    c3.setPersistenceEnabled(true);
    expect(c3.saveState() == QStringLiteral("session-only") && c3.readOnlyConfig(),
        QStringLiteral("read-only symlink starts in session-only mode"));
    c3.setThemeMode(QStringLiteral("light"));
    c3.flushPendingWrites();
    expect(c3.saveState() == QStringLiteral("session-only"), QStringLiteral("read-only symlink stays session-only"));
    expect(QString::fromUtf8(readRawFile(targetRo)) == QStringLiteral("[theme]\nmode = \"dark\"\n"),
        QStringLiteral("read-only symlink target unchanged"));
    expect(c3.pendingTomlSnippet().contains(QStringLiteral("mode = \"light\"")),
        QStringLiteral("pendingTomlSnippet includes session-only changes"));
    ::chmod(QFile::encodeName(targetRo).constData(), 0644);
    expect(writeTextFile(targetRo, "[theme]\nmode = \"system\"\n"), QStringLiteral("replace managed configuration"));
    ::chmod(QFile::encodeName(targetRo).constData(), 0444);
    c3.reload();
    expect(c3.themeMode() == "system" && !c3.pendingTomlSnippet().contains("light"),
        QStringLiteral("a changed managed configuration clears stale overrides"));
    ::chmod(QFile::encodeName(targetRo).constData(), 0644);

    // 4. FIFO -> blocked, no hang.
    QString const fifoPath = tmp.filePath(QStringLiteral("config.fifo"));
    expect(::mkfifo(QFile::encodeName(fifoPath).constData(), 0600) == 0, QStringLiteral("mkfifo"));
    RavelConfig c4(false);
    c4.loadFromPaths(fifoPath, tmp.filePath(QStringLiteral("t.toml")), false);
    c4.setPersistenceEnabled(true);
    expect(c4.saveState() == QStringLiteral("blocked"), QStringLiteral("FIFO is blocked without hang"));
    c4.setThemeMode(QStringLiteral("light"));
    c4.flushPendingWrites();
    expect(c4.saveState() == QStringLiteral("blocked"), QStringLiteral("FIFO write stays blocked"));

    // 5. > 1 MiB file -> blocked.
    QString const bigPath = tmp.filePath(QStringLiteral("big.toml"));
    QByteArray bigData(1024 * 1024 + 64, '#');
    expect(writeTextFile(bigPath, bigData), QStringLiteral("seed oversized file"));
    RavelConfig c5(false);
    c5.loadFromPaths(bigPath, tmp.filePath(QStringLiteral("t.toml")), false);
    c5.setPersistenceEnabled(true);
    expect(c5.saveState() == QStringLiteral("blocked"), QStringLiteral(">1 MiB file is blocked"));
}

void testSelfWriteIgnoredAndExternalEditAndInvalidRecovery()
{
    QTemporaryDir tmp;
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    expect(writeTextFile(cfgPath, "[theme]\nmode = \"dark\"\n"), QStringLiteral("seed watched config"));

    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, /*watchFiles=*/true);
    cfg.setPersistenceEnabled(true);

    // Self-write ignored via digest gate.
    int changedCount = 0;
    QObject::connect(&cfg, &RavelConfig::configChanged, [&changedCount]() { ++changedCount; });

    cfg.setThemeMode(QStringLiteral("light"));
    expect(changedCount == 1, QStringLiteral("setter emits configChanged once"));
    cfg.flushPendingWrites();
    pumpEvents(320); // well past 120ms watcher debounce
    expect(changedCount == 1, QStringLiteral("self-write watcher firing does NOT re-emit configChanged (got %1)").arg(changedCount));
    expect(cfg.watchedFilesForTesting().contains(cfgPath),
        QStringLiteral("watcher re-armed after atomic rename"));

    // External edit applied within 300ms.
    expect(writeTextFile(cfgPath, "[theme]\nmode = \"dark\"\n[sidebar]\nside = \"right\"\n"),
        QStringLiteral("external edit"));
    expect(waitUntil([&]() { return cfg.sidebarSide() == QStringLiteral("right") && cfg.themeMode() == QStringLiteral("dark"); }, 600),
        QStringLiteral("external edit updates properties promptly"));

    // Pending edit + external edit -> both end up on disk.
    cfg.setWindowInset(14); // pending (not yet flushed; 150ms timer running)
    expect(writeTextFile(cfgPath, "[theme]\nmode = \"dark\"\n[sidebar]\nside = \"left\"\n"),
        QStringLiteral("external edit while pending"));
    expect(waitUntil([&]() {
        QString const disk = QString::fromUtf8(readRawFile(cfgPath));
        return disk.contains(QStringLiteral("side = \"left\"")) && disk.contains(QStringLiteral("inset = 14"));
    }, 1000),
        QStringLiteral("both pending edit and external edit end up on disk"));
    expect(cfg.sidebarSide() == QStringLiteral("left") && cfg.windowInset() == 14,
        QStringLiteral("in-memory state matches merged disk state"));

    // Runtime sidebarWidth & sidebarCollapsed survive external reload when file doesn't set them.
    cfg.setSidebarWidth(350);
    cfg.setSidebarCollapsed(true);
    expect(writeTextFile(cfgPath, "[theme]\nmode = \"light\"\n[sidebar]\nside = \"left\"\n"),
        QStringLiteral("external edit without sidebar width/collapsed"));
    expect(waitUntil([&]() { return cfg.themeMode() == QStringLiteral("light"); }, 600),
        QStringLiteral("external edit reloaded"));
    expect(cfg.sidebarWidth() == 350, QStringLiteral("runtime sidebarWidth survived external reload"));
    expect(cfg.sidebarCollapsed() == true, QStringLiteral("runtime sidebarCollapsed survived external reload"));

    // Invalid file -> configEditable == false, setter changes memory only, file unchanged;
    // after file is fixed, pending edit is flushed.
    QByteArray const badBytes = "[sidebar]\nwidth = 9999\n";
    expect(writeTextFile(cfgPath, badBytes), QStringLiteral("write invalid config"));
    expect(waitUntil([&]() { return !cfg.configEditable(); }, 600),
        QStringLiteral("invalid file flips configEditable to false"));
    cfg.setWindowRadius(22);
    expect(cfg.windowRadius() == 22, QStringLiteral("setter still updates memory when invalid"));
    cfg.flushPendingWrites();
    expect(readRawFile(cfgPath) == badBytes, QStringLiteral("invalid file bytes untouched by setter/flush"));

    // Fix file -> pending radius=22 should flush onto fixed file!
    expect(writeTextFile(cfgPath, "[theme]\nmode = \"dark\"\n"), QStringLiteral("fix invalid config"));
    expect(waitUntil([&]() {
        QString const disk = QString::fromUtf8(readRawFile(cfgPath));
        return cfg.configEditable() && disk.contains(QStringLiteral("radius = 22"));
    }, 1000),
        QStringLiteral("after file fixed, pending edit flushes to disk"));
}

// RAV-57 M1: a config that breaks (invalid, garbage, unreadable) while Ravel runs keeps the last
// good looks but turns automation off, as the CLI and raveld see it; it comes back once fixed.
void approvePolicyFixture(RavelConfig& cfg)
{
    for (auto const& item : cfg.localReviews()) {
        auto const request = item.toMap();
        if (request.value("group") == "automation") {
            expect(cfg.approveLocalChange(request.value("token").toString()), QStringLiteral("approve automation fixture"));
            return;
        }
    }
}

void testBrokenConfigFailsClosedForAutomation()
{
    QTemporaryDir tmp;
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    QByteArray const good = "[theme]\nmode = \"light\"\n[sidebar]\nside = \"right\"\n"
                            "[automation]\nenabled = true\ndefault_trust = \"full-control\"\n"
                            "[automation.spaces.bank]\nlogins = \"sandboxed\"\n";
    expect(writeTextFile(cfgPath, good), QStringLiteral("M1: seed config with automation on"));

    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, /*watchFiles=*/true);
    approvePolicyFixture(cfg);
    expect(cfg.automationEnabled(), QStringLiteral("M1: automation starts on"));

    struct Broken {
        char const* label;
        std::function<void()> breakIt;
    };
    Broken const cases[] = {
        { "invalid TOML", [&]() { writeTextFile(cfgPath, "[automation\nenabled = true\n"); } },
        { "binary garbage", [&]() { writeTextFile(cfgPath, QByteArray("\x00\xff\xfe garbage \x01", 14)); } },
        { "duplicate key", [&]() { writeTextFile(cfgPath, "[automation]\nenabled = false\nenabled = true\n"); } },
        { "unreadable", [&]() { ::chmod(QFile::encodeName(cfgPath).constData(), 0); } },
    };
    for (Broken const& c : cases) {
        QString const label = QString::fromUtf8(c.label);
        c.breakIt();
        cfg.reload();
        expect(!cfg.automationEnabled(), QStringLiteral("M1 (%1): automation fails closed").arg(label));
        expect(cfg.themeMode() == QStringLiteral("light") && cfg.sidebarSide() == QStringLiteral("right"),
            QStringLiteral("M1 (%1): the last good looks are kept").arg(label));
        auto const bank = cfg.rawSpaceAutomationPolicy(QStringLiteral("bank"));
        expect(bank && bank->logins == QStringLiteral("sandboxed"),
            QStringLiteral("M1 (%1): Sandboxed logins stay sandboxed").arg(label));
        cfg.setAutomationEnabled(true);
        expect(!cfg.automationEnabled(), QStringLiteral("M1 (%1): Settings can't switch automation on while the file is broken").arg(label));

        ::chmod(QFile::encodeName(cfgPath).constData(), 0600);
        expect(writeTextFile(cfgPath, good), QStringLiteral("M1 (%1): fix the file").arg(label));
        cfg.reload();
        expect(cfg.automationEnabled(), QStringLiteral("M1 (%1): automation comes back once the file is fixed").arg(label));
    }

    // Only theme.toml breaks: config.toml read fine, so its automation settings still apply.
    expect(writeTextFile(themePath, "[colors]\naccent = \"not-a-colour\"\n"), QStringLiteral("M1: break theme.toml"));
    cfg.reload();
    expect(cfg.automationEnabled(), QStringLiteral("M1: a broken theme.toml leaves config.toml's automation as written"));
    expect(writeTextFile(cfgPath, "[automation]\nenabled = false\n"), QStringLiteral("M1: turn automation off in config.toml"));
    cfg.reload();
    expect(!cfg.automationEnabled(), QStringLiteral("M1: config.toml's off still applies while theme.toml is broken"));

    // An external-launcher user (palette.sock replaces the built-in palette) whose config breaks:
    // automation turns off, but palette.sock follows only the launcher switch (RAV-57 M5), which
    // keeps its last good value, so the launcher keeps working.
    ::chmod(QFile::encodeName(themePath).constData(), 0600);
    QFile::remove(themePath);
    expect(writeTextFile(cfgPath, "[palette]\nenabled = true\nprovider = \"walker\"\ndisable_builtin_when_external = true\n"
                                  "[automation]\nenabled = true\n"),
        QStringLiteral("M1: seed an external-launcher config"));
    cfg.reload();
    approvePolicyFixture(cfg);
    expect(cfg.automationEnabled() && !cfg.builtinPaletteActive(),
        QStringLiteral("M1: with palette.sock up, the external launcher replaces the built-in palette"));
    expect(writeTextFile(cfgPath, "[palette\nprovider = \"walker\"\n"), QStringLiteral("M1: break the launcher config"));
    cfg.reload();
    expect(!cfg.automationEnabled() && cfg.paletteEnabled() && !cfg.builtinPaletteActive(),
        QStringLiteral("M1: a broken config turns automation off but leaves the desktop launcher working"));
}

void testPersistenceDefaultOffAndThemeFilePrecedence()
{
    QTemporaryDir sentinel;
    QString const sentinelConfig = sentinel.filePath(QStringLiteral("ravel/config.toml"));
    RavelConfig defaultOff(false);
    expect(!defaultOff.persistenceEnabled(), QStringLiteral("persistenceEnabled defaults to false"));
    defaultOff.loadFromPaths(sentinelConfig, sentinel.filePath(QStringLiteral("ravel/theme.toml")), false);
    defaultOff.setThemeMode(QStringLiteral("light"));
    defaultOff.flushPendingWrites();
    expect(!QFileInfo::exists(sentinelConfig), QStringLiteral("RavelConfig(false) never creates files while persistence is off"));
    expect(defaultOff.saveState() == QStringLiteral("session-only"), QStringLiteral("disabled persistence reports session-only"));

    // theme.toml precedence + resetKey + System accent caption data.
    QTemporaryDir themeDir;
    QString const cfgPath = themeDir.filePath(QStringLiteral("config.toml"));
    QString const themePath = themeDir.filePath(QStringLiteral("theme.toml"));
    expect(writeTextFile(themePath,
               "[colors]\n"
               "glass_opacity = 0.7\n"
               "accent = \"#BB9AF7\"\n"
               "glass = \"#161B26\"\n"),
        QStringLiteral("seed theme.toml"));

    RavelConfig tc(false);
    tc.loadFromPaths(cfgPath, themePath, false);
    tc.setPersistenceEnabled(true);

    expect(std::abs(tc.glassOpacity() - 0.7) < 0.001, QStringLiteral("theme.toml glassOpacity == 0.7"));
    expect(std::abs(tc.themeFileValues().value(QStringLiteral("glassOpacity")).toDouble() - 0.7) < 0.001,
        QStringLiteral("themeFileValues.glassOpacity == 0.7"));
    expect(!tc.themeGlassOpacityExplicit(), QStringLiteral("themeGlassOpacityExplicit is false initially"));
    expect(tc.themeAccent() == QStringLiteral("system"), QStringLiteral("default themeAccent is system"));
    expect(tc.accent().name().toUpper() == QStringLiteral("#BB9AF7"),
        QStringLiteral("accent == themeFileValues.accent when themeAccent is system"));

    // RAV-256: with opening things on the desktop held back, the theme file is only counted as well. (Without a
    // QGuiApplication, as here, Qt refuses to open anything, so this can't reach a desktop either way.)
    int const launcherCalls = Ravel::HostEnvironment::qtLauncherCallsForTesting();
    int const opensBefore = tc.desktopOpenRequestCountForTesting();
    tc.setDesktopOpenSuppressedForTesting(true);
    expect(tc.openThemeFile() && tc.desktopOpenRequestCountForTesting() == opensBefore + 1
            && QFileInfo(tc.lastDesktopOpenTargetForTesting()).canonicalFilePath() == QFileInfo(themePath).canonicalFilePath(),
        QStringLiteral("RAV-256: opening the theme file is counted (target '%1')").arg(tc.lastDesktopOpenTargetForTesting()));
    expect(Ravel::HostEnvironment::qtLauncherCallsForTesting() == launcherCalls, QStringLiteral("RAV-256: nothing is opened on the desktop"));
    tc.setDesktopOpenSuppressedForTesting(false);

    tc.setThemeGlassOpacity(0.5);
    expect(std::abs(tc.glassOpacity() - 0.5) < 0.001, QStringLiteral("explicit setThemeGlassOpacity(0.5) overrides theme.toml"));
    expect(tc.themeGlassOpacityExplicit(), QStringLiteral("themeGlassOpacityExplicit becomes true"));
    tc.flushPendingWrites();
    expect(QString::fromUtf8(readRawFile(cfgPath)).contains(QStringLiteral("glass_opacity = 0.50")),
        QStringLiteral("config.toml records glass_opacity = 0.50"));

    tc.resetKey(QStringLiteral("theme"), QStringLiteral("glass_opacity"));
    expect(std::abs(tc.glassOpacity() - 0.7) < 0.001, QStringLiteral("resetKey restores theme.toml 0.7"));
    expect(!tc.themeGlassOpacityExplicit(), QStringLiteral("themeGlassOpacityExplicit returns to false after resetKey"));
    tc.flushPendingWrites();
    expect(!QString::fromUtf8(readRawFile(cfgPath)).contains(QStringLiteral("glass_opacity")),
        QStringLiteral("resetKey removes glass_opacity from config.toml"));

    // aboutToQuit flushes pending slider edit.
    tc.setThemeGlassOpacity(0.88);
    expect(tc.saveState() == QStringLiteral("pending"), QStringLiteral("slider change enters pending state"));
    QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, &tc, &RavelConfig::flushPendingWrites);
    QMetaObject::invokeMethod(QCoreApplication::instance(), "aboutToQuit", Qt::DirectConnection);
    expect(QString::fromUtf8(readRawFile(cfgPath)).contains(QStringLiteral("glass_opacity = 0.88")),
        QStringLiteral("aboutToQuit flushes pending slider value"));
}

void testSearchConfigAndAddressResolution()
{
    RavelConfig cfg(false);
    expect(cfg.searchEngine() == QStringLiteral("duckduckgo"), QStringLiteral("default search engine is duckduckgo"));
    expect(cfg.searchEngineDisplayName() == QStringLiteral("DuckDuckGo"), QStringLiteral("default search engine display name"));
    expect(cfg.searchUrlTemplate() == QStringLiteral("https://duckduckgo.com/?q=%s"), QStringLiteral("default search template"));
    expect(cfg.searchEnginePresets().size() == 7, QStringLiteral("all 7 search presets exposed"));

    // Preset templates
    expect(RavelConfig::searchTemplateForEngine(QStringLiteral("kagi")) == QStringLiteral("https://kagi.com/search?q=%s"),
        QStringLiteral("kagi preset template"));
    expect(RavelConfig::searchTemplateForEngine(QStringLiteral("google")) == QStringLiteral("https://www.google.com/search?q=%s"),
        QStringLiteral("google preset template"));
    expect(RavelConfig::searchTemplateForEngine(QStringLiteral("brave")) == QStringLiteral("https://search.brave.com/search?q=%s"),
        QStringLiteral("brave preset template"));
    expect(RavelConfig::searchTemplateForEngine(QStringLiteral("startpage")) == QStringLiteral("https://www.startpage.com/sp/search?query=%s"),
        QStringLiteral("startpage preset template"));
    expect(RavelConfig::searchTemplateForEngine(QStringLiteral("perplexity")) == QStringLiteral("https://www.perplexity.ai/search?q=%s"),
        QStringLiteral("perplexity preset template"));

    // Custom URL validation
    QString err;
    expect(RavelConfig::isValidSearchCustomUrl(QStringLiteral("https://kagi.com/search?q=%s"), &err) && err.isEmpty(),
        QStringLiteral("https custom search URL valid"));
    expect(RavelConfig::isValidSearchCustomUrl(QStringLiteral("http://localhost:8080/search?q=%s"), &err),
        QStringLiteral("http localhost custom search URL valid (SearXNG)"));
    expect(RavelConfig::isValidSearchCustomUrl(QStringLiteral("http://127.0.0.1:8888/search?q=%s"), &err),
        QStringLiteral("http 127.0.0.1 custom search URL valid"));
    expect(!RavelConfig::isValidSearchCustomUrl(QStringLiteral("https://example.com/search"), &err) && err.contains(QStringLiteral("%s")),
        QStringLiteral("missing %s rejected with plain-English hint"));
    expect(!RavelConfig::isValidSearchCustomUrl(QStringLiteral("http://example.com/search?q=%s"), &err),
        QStringLiteral("remote http:// rejected"));
    expect(!RavelConfig::isValidSearchCustomUrl(QStringLiteral("javascript:alert(%s)"), &err),
        QStringLiteral("javascript: rejected"));
    expect(!RavelConfig::isValidSearchCustomUrl(QStringLiteral("https://example.com/search?q= %s"), &err),
        QStringLiteral("whitespace in custom URL rejected"));
    expect(!RavelConfig::isValidSearchCustomUrl(QStringLiteral("https://user@example.com/search?q=%s"), &err),
        QStringLiteral("userinfo in custom URL rejected"));
    expect(!RavelConfig::isValidSearchCustomUrl(QStringLiteral("http://localhost:0/search?q=%s"), &err),
        QStringLiteral("port 0 rejected"));

    // Invalid custom URL falls back safely to DuckDuckGo
    expect(RavelConfig::searchTemplateForEngine(QStringLiteral("custom"), QStringLiteral("not-a-url"))
            == QStringLiteral("https://duckduckgo.com/?q=%s"),
        QStringLiteral("invalid custom template falls back safely to DuckDuckGo"));
    expect(!cfg.setSearchCustomUrl(QStringLiteral("javascript:alert(%s)")),
        QStringLiteral("setSearchCustomUrl rejects invalid URL"));

    // Smart address input resolution: URLs vs search queries
    QString const kagi = QStringLiteral("https://kagi.com/search?q=%s");
    QString const ddg = QStringLiteral("https://duckduckgo.com/?q=%s");
    QString const searx = QStringLiteral("http://localhost:8080/search?q=%s");

    expect(RavelConfig::resolveAddressInput(QStringLiteral("ravel://settings"), kagi) == QStringLiteral("ravel://settings"),
        QStringLiteral("internal ravel:// passes through"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("about:blank"), kagi) == QStringLiteral("about:blank"),
        QStringLiteral("about: passes through"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("about:settings"), kagi) == QStringLiteral("ravel://settings"),
        QStringLiteral("about:settings maps to ravel://settings"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("about:settings?foo=1"), kagi) == QStringLiteral("ravel://settings"),
        QStringLiteral("about:settings?foo=1 maps to ravel://settings"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("https://netflix.com/browse"), kagi) == QStringLiteral("https://netflix.com/browse"),
        QStringLiteral("explicit https:// passes through"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("http://example.com"), kagi) == QStringLiteral("http://example.com"),
        QStringLiteral("explicit http:// passes through"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("file:///tmp/test.html"), kagi) == QStringLiteral("file:///tmp/test.html"),
        QStringLiteral("explicit file:// passes through"));

    expect(RavelConfig::resolveAddressInput(QStringLiteral("localhost"), kagi) == QStringLiteral("http://localhost"),
        QStringLiteral("localhost normalizes to http://localhost"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("localhost:3000/api"), kagi) == QStringLiteral("http://localhost:3000/api"),
        QStringLiteral("localhost:3000/api normalizes to http://"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("127.0.0.1:8080"), kagi) == QStringLiteral("http://127.0.0.1:8080"),
        QStringLiteral("127.0.0.1:8080 normalizes to http://"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("[::1]:8080/health"), kagi) == QStringLiteral("http://[::1]:8080/health"),
        QStringLiteral("[::1]:8080 normalizes to http://"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("192.168.1.1"), kagi) == QStringLiteral("https://192.168.1.1"),
        QStringLiteral("non-loopback IPv4 normalizes to https://"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("netflix.com"), kagi) == QStringLiteral("https://netflix.com"),
        QStringLiteral("bare domain normalizes to https://"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("github.com/LadybirdBrowser/ladybird"), kagi)
            == QStringLiteral("https://github.com/LadybirdBrowser/ladybird"),
        QStringLiteral("domain with path normalizes to https://"));

    // Search queries (single-word, multi-word, punctuation, version numbers, `?` prefix)
    expect(RavelConfig::resolveAddressInput(QStringLiteral("netflix"), kagi) == QStringLiteral("https://kagi.com/search?q=netflix"),
        QStringLiteral("single word searches with Kagi"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("how to bake sourdough"), ddg)
            == QStringLiteral("https://duckduckgo.com/?q=how%20to%20bake%20sourdough"),
        QStringLiteral("multi-word query searches with DuckDuckGo"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("c++ vector erase"), searx)
            == QStringLiteral("http://localhost:8080/search?q=c%2B%2B%20vector%20erase"),
        QStringLiteral("punctuation query percent-encodes '+' and searches with custom SearXNG"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("std::vector"), kagi)
            == QStringLiteral("https://kagi.com/search?q=std%3A%3Avector"),
        QStringLiteral("double-colon token is a search query"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("v2.0"), kagi)
            == QStringLiteral("https://kagi.com/search?q=v2.0"),
        QStringLiteral("numeric TLD token like v2.0 is a search query"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("?example.com"), kagi)
            == QStringLiteral("https://kagi.com/search?q=example.com"),
        QStringLiteral("explicit ? prefix forces search even for domain-like text"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral("foo."), kagi)
            == QStringLiteral("https://kagi.com/search?q=foo."),
        QStringLiteral("trailing dot is a search query"));
    expect(RavelConfig::resolveAddressInput(QStringLiteral(".env"), kagi)
            == QStringLiteral("https://kagi.com/search?q=.env"),
        QStringLiteral("leading dot is a search query"));

    // RAV-223: one rule for the address bar, palette, start page and Mini Ravel. Addresses go there.
    for (auto const& [typed, want] : QList<std::pair<QString, QString>> {
             { QStringLiteral("theverge.com/tech"), QStringLiteral("https://theverge.com/tech") },
             { QStringLiteral("docs.rs"), QStringLiteral("https://docs.rs") },
             { QStringLiteral("bbc.co.uk"), QStringLiteral("https://bbc.co.uk") },
             { QStringLiteral("nas.local"), QStringLiteral("https://nas.local") },
             { QStringLiteral("wiki.corp/start"), QStringLiteral("https://wiki.corp/start") },
             { QStringLiteral("build.farm7:8080"), QStringLiteral("https://kagi.com/search?q=build.farm7%3A8080") },
             { QStringLiteral("box.unknownending:8080"), QStringLiteral("https://box.unknownending:8080") },
             { QStringLiteral("www.site.unknownending"), QStringLiteral("https://www.site.unknownending") },
             { QStringLiteral("m\u00FCnchen.de/a"), QStringLiteral("https://m\u00FCnchen.de/a") },
             { QStringLiteral("xn--mnchen-3ya.de"), QStringLiteral("https://xn--mnchen-3ya.de") },
             { QStringLiteral("::1"), QStringLiteral("http://[::1]") },
             { QStringLiteral("2001:db8::1"), QStringLiteral("https://[2001:db8::1]") },
             { QStringLiteral("file.txt"), QStringLiteral("https://kagi.com/search?q=file.txt") },
             { QStringLiteral("node.js"), QStringLiteral("https://kagi.com/search?q=node.js") },
             { QStringLiteral("what is node.js"), QStringLiteral("https://kagi.com/search?q=what%20is%20node.js") },
             { QStringLiteral("3.14"), QStringLiteral("https://kagi.com/search?q=3.14") },
             { QStringLiteral("a::b"), QStringLiteral("https://kagi.com/search?q=a%3A%3Ab") },
             { QStringLiteral("[1:2]"), QStringLiteral("https://kagi.com/search?q=%5B1%3A2%5D") },
             { QStringLiteral("https://"), QStringLiteral("https://kagi.com/search?q=https%3A%2F%2F") },
             { QStringLiteral("someone@example.com"), QStringLiteral("https://kagi.com/search?q=someone%40example.com") },
             // Written out in the address bar, these open as they always did; a script never does.
             { QStringLiteral("file:///etc/hosts"), QStringLiteral("file:///etc/hosts") },
             { QStringLiteral("data:text/html,hi"), QStringLiteral("data:text/html,hi") },
             { QStringLiteral("ravel://settings"), QStringLiteral("ravel://settings") },
             { QStringLiteral("about:blank"), QStringLiteral("about:blank") },
             { QStringLiteral("about:settings"), QStringLiteral("ravel://settings") },
             { QStringLiteral("javascript:alert(1)"), QString() },
         }) {
        expect(RavelConfig::resolveAddressInput(typed, kagi) == want,
            QStringLiteral("RAV-223: '%1' opens %2 (got %3)").arg(typed, want, RavelConfig::resolveAddressInput(typed, kagi)));
    }

    // Strict TOML rejection & comment-preserving persistence for [search]
    RavelConfig invalid(false);
    expect(!invalid.loadFromTomlStrings(QStringLiteral("[search]\nengine = \"bing\"\n")),
        QStringLiteral("unknown search.engine rejected"));
    expect(!invalid.loadFromTomlStrings(QStringLiteral("[search]\ncustom_url = \"http://evil.com/?q=%s\"\n")),
        QStringLiteral("non-local http search.custom_url rejected"));
    expect(invalid.loadFromTomlStrings(QStringLiteral("[search]\nunknown = \"x\"\n"))
            && invalid.configWarnings() == QStringList { QStringLiteral("search.unknown") },
        QStringLiteral("unknown field in [search] ignored with a warning (RAV-6)"));

    QTemporaryDir tmp;
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    expect(writeTextFile(cfgPath,
               "# Keep my comment\n"
               "[search]\n"
               "engine = \"duckduckgo\" # default\n"),
        QStringLiteral("seed search config"));
    RavelConfig persist(false);
    persist.loadFromPaths(cfgPath, themePath, false);
    persist.setPersistenceEnabled(true);
    persist.setSearchEngine(QStringLiteral("custom"));
    expect(persist.setSearchCustomUrl(QStringLiteral("http://localhost:8080/search?q=%s")),
        QStringLiteral("persist custom local SearXNG URL"));
    persist.flushPendingWrites();
    QString const saved = QString::fromUtf8(readRawFile(cfgPath));
    expect(saved.contains(QStringLiteral("# Keep my comment")) && saved.contains(QStringLiteral("# default")),
        QStringLiteral("search config persistence preserves comments"));
    expect(persist.resolveAddressInput(QStringLiteral("linux")) == QStringLiteral("http://localhost:8080/search?q=linux"),
        QStringLiteral("instance resolveAddressInput uses persisted custom URL"));
    persist.resetKey(QStringLiteral("search"), QStringLiteral("engine"));
    expect(persist.searchEngine() == QStringLiteral("duckduckgo"),
        QStringLiteral("resetKey restores default search engine"));
}

void testTabHoverCardsConfig()
{
    RavelConfig defCfg(false);
    expect(defCfg.tabHoverCards(), QStringLiteral("tabs.hover_cards defaults to true"));

    RavelConfig badCfg(false);
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[tabs]\nhover_cards = \"yes\"\n")),
        QStringLiteral("tabs.hover_cards rejects non-boolean string"));
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[tabs]\nhover_cards = 1\n")),
        QStringLiteral("tabs.hover_cards rejects integer"));

    QTemporaryDir tmp;
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);
    cfg.setTabHoverCards(false);
    cfg.flushPendingWrites();
    expect(!cfg.tabHoverCards(), QStringLiteral("setTabHoverCards(false) updates state"));

    RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    expect(!reloaded.tabHoverCards(), QStringLiteral("tabs.hover_cards = false round-trips from disk"));

    cfg.resetCategory(QStringLiteral("tabs"));
    cfg.flushPendingWrites();
    expect(cfg.tabHoverCards(), QStringLiteral("resetCategory(tabs) restores tabs.hover_cards to true"));
}

void testStartPageConfig()
{
    RavelConfig defCfg(false);
    expect(defCfg.newTabPage() == QStringLiteral("start-page")
            && defCfg.newTabUrl().isEmpty()
            && defCfg.startPageLayout() == QStringLiteral("full")
            && !defCfg.startPageShortcutLabels()
            && defCfg.startPageShortcuts() == QStringLiteral("essentials"),
        QStringLiteral("RAV-67: start page config defaults match specification"));

    RavelConfig badCfg(false);
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[tabs]\nnew_tab_page = \"clock\"\n")),
        QStringLiteral("tabs.new_tab_page rejects unknown value"));
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[tabs]\nstart_page_layout = \"grid\"\n")),
        QStringLiteral("tabs.start_page_layout rejects unknown value"));
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[tabs]\nstart_page_shortcuts = \"none\"\n")),
        QStringLiteral("tabs.start_page_shortcuts rejects unknown value"));
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[tabs]\nstart_page_shortcut_labels = \"yes\"\n")),
        QStringLiteral("tabs.start_page_shortcut_labels rejects non-bool"));
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[tabs]\nnew_tab_url = \"javascript:alert(1)\"\n")),
        QStringLiteral("tabs.new_tab_url rejects javascript: URL"));
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[tabs]\nnew_tab_url = \"file:///etc/passwd\"\n")),
        QStringLiteral("tabs.new_tab_url rejects file: URL"));
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[tabs]\nnew_tab_url = \"notahost\"\n")),
        QStringLiteral("tabs.new_tab_url rejects invalid bare host"));

    QTemporaryDir tmp;
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);
    cfg.setNewTabPage(QStringLiteral("website"));
    expect(cfg.setNewTabUrl(QStringLiteral("kagi.com")) && cfg.newTabUrl() == QStringLiteral("https://kagi.com"),
        QStringLiteral("setNewTabUrl normalizes bare host to https://"));
    expect(cfg.setNewTabUrl(QStringLiteral("localhost:8080/home"))
            && cfg.newTabUrl() == QStringLiteral("https://localhost:8080/home"),
        QStringLiteral("setNewTabUrl normalizes bare host:port with path to https://"));
    expect(!cfg.setNewTabUrl(QStringLiteral("javascript:123"))
            && cfg.newTabUrl() == QStringLiteral("https://localhost:8080/home"),
        QStringLiteral("setNewTabUrl rejects javascript:123 scheme"));
    expect(!cfg.setNewTabUrl(QStringLiteral("data:text/html,hi"))
            && cfg.newTabUrl() == QStringLiteral("https://localhost:8080/home"),
        QStringLiteral("setNewTabUrl refuses data: URL"));
    cfg.setNewTabUrl(QStringLiteral("kagi.com"));
    cfg.setStartPageLayout(QStringLiteral("search-and-shortcuts"));
    cfg.setStartPageShortcutLabels(true);
    cfg.setStartPageShortcuts(QStringLiteral("custom"));
    cfg.flushPendingWrites();

    RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    expect(reloaded.newTabPage() == QStringLiteral("website")
            && reloaded.newTabUrl() == QStringLiteral("https://kagi.com")
            && reloaded.startPageLayout() == QStringLiteral("search-and-shortcuts")
            && reloaded.startPageShortcutLabels()
            && reloaded.startPageShortcuts() == QStringLiteral("custom"),
        QStringLiteral("RAV-67: all 5 start page config keys round-trip from disk"));

    cfg.resetCategory(QStringLiteral("tabs"));
    cfg.flushPendingWrites();
    expect(cfg.newTabPage() == QStringLiteral("start-page")
            && cfg.newTabUrl().isEmpty()
            && cfg.startPageLayout() == QStringLiteral("full")
            && !cfg.startPageShortcutLabels()
            && cfg.startPageShortcuts() == QStringLiteral("essentials"),
        QStringLiteral("resetCategory(tabs) restores all 5 start page keys to defaults"));
}

void testSpaceLoginsConfig()
{
    RavelConfig defCfg(false);
    expect(defCfg.spaceLoginsMode(QStringLiteral("default")) == QStringLiteral("shared")
            && !defCfg.spaceKeepsLogins(QStringLiteral("default")),
        QStringLiteral("spaceLoginsMode defaults to shared"));
    expect(defCfg.spaceLoginsMode(QStringLiteral("automation")) == QStringLiteral("sandboxed")
            && defCfg.spaceKeepsLogins(QStringLiteral("automation"))
            && defCfg.spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("own"),
        QStringLiteral("RAV-130: the Automation Space has its own logins, kept, unless the person chose otherwise"));

    RavelConfig badCfg(false);
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[automation.spaces.automation]\nlogins = \"private\"\n")),
        QStringLiteral("invalid logins value fails whole config strictly"));
    expect(badCfg.loadFromTomlStrings(QStringLiteral("[automation.spaces.automation]\nlogin_mode = \"sandboxed\"\n"))
            && badCfg.configWarnings() == QStringList { QStringLiteral("automation.spaces.automation.login_mode") }
            && badCfg.spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("own"),
        QStringLiteral("unknown field in automation.spaces ignored with a warning (RAV-6)"));

    QTemporaryDir tmp;
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);

    cfg.setSpaceAutomationTrust(QStringLiteral("automation"), QStringLiteral("full-control"));
    cfg.setSpaceSharedOnly("automation", true);
    cfg.setSpaceLoginsMode(QStringLiteral("automation"), QStringLiteral("sandboxed"));
    cfg.flushPendingWrites();

    expect(cfg.spaceLoginsMode(QStringLiteral("automation")) == QStringLiteral("sandboxed"),
        QStringLiteral("setSpaceLoginsMode updates in-memory state"));

    RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    expect(reloaded.lastConfigValid(), QStringLiteral("persisted logins config reloads validly"));
    expect(reloaded.spaceSharedOnly("automation"), "Explicit sharing mode round-trips through disk");
    expect(reloaded.spaceLoginsMode(QStringLiteral("automation")) == QStringLiteral("sandboxed"),
        QStringLiteral("logins = sandboxed round-trips from disk"));

    expect(cfg.migrateSpaceAutomationPolicy(QStringLiteral("automation"), QStringLiteral("agent_space")),
        QStringLiteral("migrateSpaceAutomationPolicy preserves logins"));
    cfg.flushPendingWrites();
    expect(cfg.spaceLoginsMode(QStringLiteral("agent_space")) == QStringLiteral("sandboxed"),
        QStringLiteral("migrated Space retains logins = sandboxed"));
    expect(cfg.spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("own"),
        QStringLiteral("old Space key reverts to its default after migration"));

    expect(cfg.spaceSharedOnly("agent_space") && !cfg.spaceSharedOnly("automation"), "Migration moves the visibility restriction");
    cfg.resetKey("automation.spaces.agent_space", "shared_only");
    expect(!cfg.spaceSharedOnly("agent_space"), "Reset removes the visibility restriction");
    cfg.resetKey(QStringLiteral("automation.spaces.agent_space"), QStringLiteral("logins"));
    expect(cfg.spaceLoginsMode(QStringLiteral("agent_space")) == QStringLiteral("shared"),
        QStringLiteral("resetKey resets logins to shared"));

    cfg.setSpaceLoginsMode(QStringLiteral("agent_space"), QStringLiteral("sandboxed"));
    cfg.resetCategory(QStringLiteral("automation"));
    cfg.flushPendingWrites();
    expect(cfg.spaceLoginsMode(QStringLiteral("agent_space")) == QStringLiteral("shared"),
        QStringLiteral("resetCategory(automation) clears logins back to shared"));

    // RAV-130: "Its own, kept", Private and Share for the Automation Space; "own" is only for that Space.
    cfg.setSpaceLoginsMode(QStringLiteral("automation"), QStringLiteral("sandboxed"));
    expect(cfg.spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("sandboxed")
            && !cfg.spaceKeepsLogins(QStringLiteral("automation")),
        QStringLiteral("RAV-130: Private is not kept"));
    cfg.setSpaceLoginsMode(QStringLiteral("automation"), QStringLiteral("own"));
    cfg.setSpaceLoginsMode(QStringLiteral("agent_space"), QStringLiteral("own"));
    cfg.flushPendingWrites();
    RavelConfig own(false);
    own.loadFromPaths(cfgPath, themePath, false);
    expect(own.lastConfigValid() && own.spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("own")
            && own.spaceKeepsLogins(QStringLiteral("automation")),
        QStringLiteral("RAV-130: logins = own round-trips from disk"));
    expect(!own.spaceKeepsLogins(QStringLiteral("agent_space"))
            && own.spaceLoginsMode(QStringLiteral("agent_space")) == QStringLiteral("shared"),
        QStringLiteral("RAV-130: another Space can't be set to own yet"));
    cfg.setSpaceLoginsMode(QStringLiteral("automation"), QStringLiteral("shared"));
    expect(cfg.spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("own"),
        QStringLiteral("RAV-130: shared without permission for agents never means the person's logins"));
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("automation"), true);
    expect(cfg.spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("shared")
            && cfg.spaceLoginsMode(QStringLiteral("automation")) == QStringLiteral("shared"),
        QStringLiteral("RAV-130: Share saved logins still works when the person picks it"));
}

void testReaderConfig()
{
    RavelConfig defCfg(false);
    expect(defCfg.readerTheme() == QStringLiteral("match"), QStringLiteral("reader.theme defaults to match"));
    expect(defCfg.readerFont() == QStringLiteral("serif"), QStringLiteral("reader.font defaults to serif"));
    expect(defCfg.readerFontSize() == 18, QStringLiteral("reader.font_size defaults to 18"));
    expect(defCfg.readerMaxWidth() == 680, QStringLiteral("reader.max_width defaults to 680"));
    expect(std::abs(defCfg.readerLineHeight() - 1.65) < 1e-6, QStringLiteral("reader.line_height defaults to 1.65"));

    struct BadCase {
        QString toml;
        QString expectedError;
    };
    QVector<BadCase> const badCases = {
        { QStringLiteral("[reader]\ntheme = \"paper\"\n"),
            QStringLiteral("invalid reader.theme 'paper' (expected \"match\", \"light\", \"dark\", or \"sepia\")") },
        { QStringLiteral("[reader]\ntheme = \"Dark\"\n"),
            QStringLiteral("invalid reader.theme 'Dark' (expected \"match\", \"light\", \"dark\", or \"sepia\")") },
        { QStringLiteral("[reader]\nfont = \"comic\"\n"),
            QStringLiteral("invalid reader.font 'comic' (expected \"sans\", \"serif\", or \"mono\")") },
        { QStringLiteral("[reader]\nfont_size = 13\n"),
            QStringLiteral("reader.font_size must be between 14 and 26") },
        { QStringLiteral("[reader]\nfont_size = 27\n"),
            QStringLiteral("reader.font_size must be between 14 and 26") },
        { QStringLiteral("[reader]\nmax_width = 559\n"),
            QStringLiteral("reader.max_width must be between 560 and 840") },
        { QStringLiteral("[reader]\nmax_width = 841\n"),
            QStringLiteral("reader.max_width must be between 560 and 840") },
        { QStringLiteral("[reader]\nline_height = 1.39\n"),
            QStringLiteral("reader.line_height must be between 1.4 and 2.0") },
        { QStringLiteral("[reader]\nline_height = 2.01\n"),
            QStringLiteral("reader.line_height must be between 1.4 and 2.0") },
        { QStringLiteral("[reader]\nline_height = nan\n"),
            QStringLiteral("reader.line_height must be between 1.4 and 2.0") },
        { QStringLiteral("[reader]\nline_height = inf\n"),
            QStringLiteral("reader.line_height must be between 1.4 and 2.0") },
    };
    for (BadCase const& c : badCases) {
        RavelConfig bad(false);
        expect(!bad.loadFromTomlStrings(c.toml),
            QStringLiteral("reader invalid config rejected: %1").arg(c.toml.trimmed()));
        expect(bad.lastConfigError() == c.expectedError,
            QStringLiteral("reader error exact match: got '%1', expected '%2'")
                .arg(bad.lastConfigError(), c.expectedError));
    }

    QTemporaryDir tmp;
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);

    // Invalid setters are silent no-ops with no file written.
    cfg.setReaderTheme(QStringLiteral("paper"));
    cfg.setReaderFont(QStringLiteral("comic"));
    cfg.setReaderFontSize(13);
    cfg.setReaderFontSize(27);
    cfg.setReaderMaxWidth(559);
    cfg.setReaderMaxWidth(841);
    cfg.setReaderLineHeight(1.39);
    cfg.setReaderLineHeight(2.01);
    cfg.setReaderLineHeight(std::numeric_limits<double>::quiet_NaN());
    cfg.setReaderLineHeight(std::numeric_limits<double>::infinity());
    cfg.flushPendingWrites();
    expect(!QFileInfo::exists(cfgPath), QStringLiteral("invalid reader setters write nothing"));
    expect(cfg.readerTheme() == QStringLiteral("match"), QStringLiteral("invalid readerTheme unchanged"));
    expect(cfg.readerFont() == QStringLiteral("serif"), QStringLiteral("invalid readerFont unchanged"));
    expect(cfg.readerFontSize() == 18, QStringLiteral("invalid readerFontSize unchanged"));
    expect(cfg.readerMaxWidth() == 680, QStringLiteral("invalid readerMaxWidth unchanged"));
    expect(std::abs(cfg.readerLineHeight() - 1.65) < 1e-6, QStringLiteral("invalid readerLineHeight unchanged"));

    // stepReaderFontSize clamps to [14, 26].
    cfg.stepReaderFontSize(20);
    expect(cfg.readerFontSize() == 26, QStringLiteral("stepReaderFontSize clamps high at 26"));
    cfg.stepReaderFontSize(-50);
    expect(cfg.readerFontSize() == 14, QStringLiteral("stepReaderFontSize clamps low at 14"));

    // line_height rounding: 1.655 -> 1.66, written as 1.66.
    cfg.setReaderLineHeight(1.655);
    cfg.setReaderTheme(QStringLiteral("dark"));
    cfg.setReaderFont(QStringLiteral("sans"));
    cfg.setReaderMaxWidth(600);
    cfg.flushPendingWrites();

    expect(std::abs(cfg.readerLineHeight() - 1.66) < 1e-6, QStringLiteral("1.655 rounds to 1.66"));
    QString const saved = QString::fromUtf8(readRawFile(cfgPath));
    expect(saved.contains(QStringLiteral("line_height = 1.66")),
        QStringLiteral("rounded line_height written as 1.66, got:\n%1").arg(saved));

    RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    expect(reloaded.lastConfigValid(), QStringLiteral("persisted [reader] reloads validly"));
    expect(reloaded.readerTheme() == QStringLiteral("dark"), QStringLiteral("reloaded readerTheme"));
    expect(reloaded.readerFont() == QStringLiteral("sans"), QStringLiteral("reloaded readerFont"));
    expect(reloaded.readerFontSize() == 14, QStringLiteral("reloaded readerFontSize"));
    expect(reloaded.readerMaxWidth() == 600, QStringLiteral("reloaded readerMaxWidth"));
    expect(std::abs(reloaded.readerLineHeight() - 1.66) < 1e-6, QStringLiteral("reloaded readerLineHeight"));

    // resetCategory("reader") restores defaults and removes all 5 keys from disk.
    cfg.resetCategory(QStringLiteral("reader"));
    cfg.flushPendingWrites();
    expect(cfg.readerTheme() == QStringLiteral("match"), QStringLiteral("reset readerTheme"));
    expect(cfg.readerFont() == QStringLiteral("serif"), QStringLiteral("reset readerFont"));
    expect(cfg.readerFontSize() == 18, QStringLiteral("reset readerFontSize"));
    expect(cfg.readerMaxWidth() == 680, QStringLiteral("reset readerMaxWidth"));
    expect(std::abs(cfg.readerLineHeight() - 1.65) < 1e-6, QStringLiteral("reset readerLineHeight"));
    QString const afterReset = QString::fromUtf8(readRawFile(cfgPath));
    expect(!afterReset.contains(QStringLiteral("theme ="))
            && !afterReset.contains(QStringLiteral("font ="))
            && !afterReset.contains(QStringLiteral("font_size ="))
            && !afterReset.contains(QStringLiteral("max_width ="))
            && !afterReset.contains(QStringLiteral("line_height =")),
        QStringLiteral("resetCategory(reader) removes keys from file, got:\n%1").arg(afterReset));
}

void testAppearanceStrictness()
{
    RavelConfig defCfg(false);
    expect(defCfg.appIcon() == QStringLiteral("carbon"), QStringLiteral("default appIcon is carbon"));
    expect(defCfg.appIconDesktop(), QStringLiteral("default appIconDesktop is true"));
    expect(defCfg.appIconVariants()
            == QStringList { QStringLiteral("carbon"), QStringLiteral("vapor"), QStringLiteral("slate"), QStringLiteral("indigo") },
        QStringLiteral("appIconVariants lists all 4 variants"));

    RavelConfig badCfg(false);
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[appearance]\napp_icon = \"Vapor\"\n")),
        QStringLiteral("rejects uppercase appearance.app_icon"));
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[appearance]\napp_icon = \"neon\"\n")),
        QStringLiteral("rejects unknown appearance.app_icon"));
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[appearance]\napp_icon = vapor\n")),
        QStringLiteral("rejects unquoted appearance.app_icon"));
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[appearance]\napp_icon_desktop = \"yes\"\n")),
        QStringLiteral("rejects non-bool appearance.app_icon_desktop"));
    expect(badCfg.loadFromTomlStrings(QStringLiteral("[appearance]\nicon = \"x\"\n"))
            && badCfg.configWarnings() == QStringList { QStringLiteral("appearance.icon") },
        QStringLiteral("ignores unknown field in [appearance] with a warning (RAV-6)"));

    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid for appearance test"));
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);

    cfg.setAppIcon(QStringLiteral("vapor"));
    cfg.setAppIconDesktop(false);
    cfg.flushPendingWrites();
    expect(cfg.appIcon() == QStringLiteral("vapor"), QStringLiteral("setAppIcon updates state"));
    expect(!cfg.appIconDesktop(), QStringLiteral("setAppIconDesktop updates state"));

    cfg.resetKey(QStringLiteral("appearance"), QStringLiteral("app_icon"));
    expect(cfg.appIcon() == QStringLiteral("carbon"), QStringLiteral("resetKey(appearance, app_icon) restores carbon"));
    cfg.resetKey(QStringLiteral("appearance"), QStringLiteral("app_icon_desktop"));
    expect(cfg.appIconDesktop(), QStringLiteral("resetKey(appearance, app_icon_desktop) restores true"));

    cfg.setAppIcon(QStringLiteral("indigo"));
    cfg.setAppIconDesktop(false);
    cfg.resetCategory(QStringLiteral("appearance"));
    cfg.flushPendingWrites();
    expect(cfg.appIcon() == QStringLiteral("carbon"), QStringLiteral("resetCategory(appearance) restores appIcon"));
    expect(cfg.appIconDesktop(), QStringLiteral("resetCategory(appearance) restores appIconDesktop"));
}

void testAutomationSpaceEnabledConfig()
{
    RavelConfig defCfg(false);
    expect(!defCfg.automationEnabled(), QStringLiteral("automation.enabled defaults to false"));
    expect(defCfg.automationSpaceEnabled(), QStringLiteral("automation.automation_space_enabled defaults to true"));
    expect(!defCfg.automationSpaceEffectiveEnabled(),
        QStringLiteral("automationSpaceEffectiveEnabled is false while master automation.enabled is false"));

    RavelConfig badCfg(false);
    expect(!badCfg.loadFromTomlStrings(QStringLiteral("[automation]\nautomation_space_enabled = \"no\"\n")),
        QStringLiteral("non-bool automation.automation_space_enabled fails strictly"));

    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid for automation_space_enabled test"));
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));

    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);
    cfg.setAutomationEnabled(true);
    expect(cfg.automationSpaceEffectiveEnabled(),
        QStringLiteral("automationSpaceEffectiveEnabled is true when both flags are true"));
    cfg.setAutomationSpaceEnabled(false);
    cfg.flushPendingWrites();

    expect(!cfg.automationSpaceEnabled(), QStringLiteral("setAutomationSpaceEnabled(false) updates state"));
    expect(!cfg.automationSpaceEffectiveEnabled(),
        QStringLiteral("automationSpaceEffectiveEnabled is false when automationSpaceEnabled is false"));

    RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    expect(reloaded.lastConfigValid(), QStringLiteral("reloaded automation_space_enabled config is valid"));
    expect(reloaded.automationEnabled() && !reloaded.automationSpaceEnabled(),
        QStringLiteral("automation_space_enabled = false round-trips from disk"));

    cfg.resetKey(QStringLiteral("automation"), QStringLiteral("automation_space_enabled"));
    expect(cfg.automationSpaceEnabled(),
        QStringLiteral("resetKey(automation, automation_space_enabled) restores true"));

    cfg.setAutomationSpaceEnabled(false);
    cfg.resetCategory(QStringLiteral("automation"));
    cfg.flushPendingWrites();
    expect(!cfg.automationEnabled() && cfg.automationSpaceEnabled(),
        QStringLiteral("resetCategory(automation) restores enabled=false and automation_space_enabled=true"));
}

void testAutomationSpaceDefaultsSignedInOff()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid for automation defaults test"));
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));

    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);
    cfg.configureAutomationSpaceDefaults(QStringLiteral("automation"));
    cfg.flushPendingWrites();

    expect(cfg.spaceAutomationTrust(QStringLiteral("automation")) == QStringLiteral("read-only"),
        QStringLiteral("RAV-127: configureAutomationSpaceDefaults sets trust=read-only"));
    expect(!cfg.spaceAutomationAllowAuth(QStringLiteral("automation")),
        QStringLiteral("RAV-127: configureAutomationSpaceDefaults sets allow_agent_auth=false"));

    QFile f(cfgPath);
    expect(f.open(QIODevice::ReadOnly | QIODevice::Text), QStringLiteral("RAV-127: config.toml readable"));
    QString const toml = QString::fromUtf8(f.readAll());
    expect(toml.contains(QStringLiteral("trust = \"read-only\"")),
        QStringLiteral("RAV-127: config.toml writes trust = \"read-only\""));
    expect(toml.contains(QStringLiteral("allow_agent_auth = false")),
        QStringLiteral("RAV-127: config.toml writes allow_agent_auth = false"));

    RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    expect(reloaded.lastConfigValid()
            && reloaded.spaceAutomationTrust(QStringLiteral("automation")) == QStringLiteral("read-only")
            && !reloaded.spaceAutomationAllowAuth(QStringLiteral("automation")),
        QStringLiteral("RAV-127: reloaded config preserves trust=read-only and allow_agent_auth=false"));
}


void testAutomationSpaceLoginsOffMigration()
{
    // Case A: Pre-nightly.8 config with Automation Space on Share, plus Personal and Test on Share.
    // Migration flips ONLY Automation Space to Off, records the flag, and leaves other Spaces untouched.
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("temp dir valid for RAV-49 migration test"));
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    QString const migPath = tmp.filePath(QStringLiteral("state/ravel/migrations.json"));

    expect(writeTextFile(cfgPath, QByteArrayLiteral(
               "[automation]\n"
               "enabled = true\n"
               "\n"
               "[automation.spaces.automation]\n"
               "trust = \"full-control\"\n"
               "allow_agent_auth = true\n"
               "allowed_domains = [\"example.com\"]\n"
               "\n"
               "[automation.spaces.default]\n"
               "trust = \"full-control\"\n"
               "allow_agent_auth = true\n"
               "allowed_domains = [\"github.com\"]\n"
               "\n"
               "[automation.spaces.test]\n"
               "trust = \"read-only\"\n"
               "allow_agent_auth = true\n")),
        QStringLiteral("RAV-49: wrote pre-nightly.8 config"));

    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);
    approvePolicyFixture(cfg);
    expect(cfg.migrateAutomationSpaceLoginsOffOnce(migPath),
        QStringLiteral("RAV-49: first migration returns true when Automation Space was Share"));
    expect(cfg.spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("own")
            && !cfg.spaceAutomationAllowAuth(QStringLiteral("automation"))
            && cfg.spaceAutomationTrust(QStringLiteral("automation")) == QStringLiteral("full-control")
            && cfg.spaceAutomationAllowedDomains(QStringLiteral("automation")) == QStringList { QStringLiteral("example.com") },
        QStringLiteral("RAV-49: Automation Space stops sharing while keeping trust and allowed domains"));
    expect(cfg.spaceEffectiveLoginsMode(QStringLiteral("default")) == QStringLiteral("shared")
            && cfg.spaceAutomationAllowAuth(QStringLiteral("default"))
            && cfg.spaceEffectiveLoginsMode(QStringLiteral("test")) == QStringLiteral("shared")
            && cfg.spaceAutomationAllowAuth(QStringLiteral("test")),
        QStringLiteral("RAV-49: Personal and Test Spaces stay untouched on Share"));
    expect(QString::fromUtf8(readRawFile(migPath)).contains(QStringLiteral("\"automation_space_logins_off_v1\":true")),
        QStringLiteral("RAV-49: migration flag written to migrations.json"));

    // Case B: User turns Share back on for Automation Space; re-running migration must NOT flip it back.
    cfg.setSpaceAutomationAllowAuth(QStringLiteral("automation"), true);
    cfg.flushPendingWrites();
    RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    reloaded.setPersistenceEnabled(true);
    expect(!reloaded.migrateAutomationSpaceLoginsOffOnce(migPath)
            && reloaded.spaceAutomationAllowAuth(QStringLiteral("automation"))
            && reloaded.spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("shared"),
        QStringLiteral("RAV-49: second run does not flip a later user choice back to Off"));

    // Case C: Sandboxed Automation Space is left sandboxed and migration flag is recorded.
    {
        QTemporaryDir sbTmp;
        QString const sbCfgPath = sbTmp.filePath(QStringLiteral("config.toml"));
        QString const sbMigPath = sbTmp.filePath(QStringLiteral("migrations.json"));
        expect(writeTextFile(sbCfgPath, QByteArrayLiteral(
                   "[automation]\n"
                   "enabled = true\n"
                   "\n"
                   "[automation.spaces.automation]\n"
                   "trust = \"read-only\"\n"
                   "logins = \"sandboxed\"\n"
                   "allow_agent_auth = true\n")),
            QStringLiteral("RAV-49: wrote sandboxed automation config"));
        RavelConfig sbCfg(false);
        sbCfg.loadFromPaths(sbCfgPath, sbTmp.filePath(QStringLiteral("theme.toml")), false);
        sbCfg.setPersistenceEnabled(true);
        expect(!sbCfg.migrateAutomationSpaceLoginsOffOnce(sbMigPath)
                && sbCfg.spaceEffectiveLoginsMode(QStringLiteral("automation")) == QStringLiteral("sandboxed")
                && QString::fromUtf8(readRawFile(sbMigPath)).contains(QStringLiteral("\"automation_space_logins_off_v1\":true")),
            QStringLiteral("RAV-49: sandboxed Automation Space stays sandboxed and records flag"));
    }

    // Case D: Fresh config (no automation section) is untouched and records flag so later Share sticks.
    {
        QTemporaryDir freshTmp;
        QString const freshCfgPath = freshTmp.filePath(QStringLiteral("config.toml"));
        QString const freshMigPath = freshTmp.filePath(QStringLiteral("migrations.json"));
        RavelConfig freshCfg(false);
        freshCfg.loadFromPaths(freshCfgPath, freshTmp.filePath(QStringLiteral("theme.toml")), false);
        freshCfg.setPersistenceEnabled(true);
        expect(!freshCfg.migrateAutomationSpaceLoginsOffOnce(freshMigPath)
                && !QFileInfo::exists(freshCfgPath)
                && QString::fromUtf8(readRawFile(freshMigPath)).contains(QStringLiteral("\"automation_space_logins_off_v1\":true")),
            QStringLiteral("RAV-49: fresh config stays untouched and records migration flag"));
    }

    // Case E: Read-only config.toml with Automation Space on Share fails safe without writing migration flag.
    {
        QTemporaryDir roTmp;
        QString const roCfgPath = roTmp.filePath(QStringLiteral("config.toml"));
        QString const roMigPath = roTmp.filePath(QStringLiteral("migrations.json"));
        expect(writeTextFile(roCfgPath, QByteArrayLiteral(
                   "[automation]\n"
                   "enabled = true\n"
                   "\n"
                   "[automation.spaces.automation]\n"
                   "trust = \"full-control\"\n"
                   "allow_agent_auth = true\n")),
            QStringLiteral("RAV-49: wrote read-only automation config"));
        expect(QFile::setPermissions(roCfgPath, QFileDevice::ReadOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther),
            QStringLiteral("RAV-49: marked config read-only"));
        RavelConfig roCfg(false);
        roCfg.loadFromPaths(roCfgPath, roTmp.filePath(QStringLiteral("theme.toml")), false);
        roCfg.setPersistenceEnabled(true);
        approvePolicyFixture(roCfg);
        bool const roMigrated = roCfg.migrateAutomationSpaceLoginsOffOnce(roMigPath);
        QFile::setPermissions(roCfgPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        expect(!roMigrated
                && !QFileInfo::exists(roMigPath)
                && roCfg.spaceAutomationAllowAuth(QStringLiteral("automation")),
            QStringLiteral("RAV-49: read-only config does not mutate state or record migration flag"));
    }
}

void testUseDefaultKeepsMigratedLegacyMeaning()
{
    // Review must-fix: with only old keys on disk, the kind's menu shows "Use default" checked.
    // Clicking it is a no-op click: it may migrate, but must keep what the old keys meant.
    struct Case {
        char const* legacy;
        char const* kind;
        char const* expectSleep;
        char const* expectUnload;
    };
    for (Case const& c : { Case { "exempt_pinned = true\n", "pinned", "freeze", "" },
             Case { "exempt_pinned = true\n", "essentials", "freeze", "" },
             Case { "discard_after = \"1h\"\n", "today", "unload", "1h" },
             Case { "discard_after = \"never\"\n", "today", "freeze", "" } }) {
        QTemporaryDir tmp;
        QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
        QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
        {
            QFile f(cfgPath);
            expect(f.open(QIODevice::WriteOnly), QStringLiteral("write legacy config"));
            f.write(QByteArray("[lifecycle]\n") + c.legacy);
        }
        QString const kind = QString::fromLatin1(c.kind);
        QString const label = QStringLiteral("%1 + Use default on %2").arg(QString::fromLatin1(c.legacy).trimmed(), kind);
        RavelConfig cfg(false);
        cfg.loadFromPaths(cfgPath, themePath, false);
        cfg.setPersistenceEnabled(true);
        expect(cfg.lifecycleKindSleep(kind).isEmpty(), QStringLiteral("%1: nothing of its own before").arg(label));
        expect(cfg.setLifecycleKindSleep(kind, QString()), QStringLiteral("%1: the click migrates").arg(label));
        cfg.flushPendingWrites();
        expect(!cfg.lifecycleHasLegacyKeys(), QStringLiteral("%1: old keys are gone").arg(label));
        expect(cfg.lifecycleKindSleep(kind) == QString::fromLatin1(c.expectSleep)
                && cfg.lifecycleKindUnloadAfter(kind) == QString::fromLatin1(c.expectUnload),
            QStringLiteral("%1: keeps the old meaning, got '%2' '%3'").arg(label, cfg.lifecycleKindSleep(kind), cfg.lifecycleKindUnloadAfter(kind)));
        RavelConfig reloaded(false);
        reloaded.loadFromPaths(cfgPath, themePath, false);
        expect(reloaded.lifecycleKindSleep(kind) == QString::fromLatin1(c.expectSleep)
                && reloaded.lifecycleKindUnloadAfter(kind) == QString::fromLatin1(c.expectUnload),
            QStringLiteral("%1: on disk too").arg(label));
        // A second click is a real no-op, and Use default still clears a level the user chose.
        expect(!cfg.setLifecycleKindSleep(kind, QString()) || cfg.lifecycleKindSleep(kind).isEmpty(),
            QStringLiteral("%1: second click").arg(label));
    }

    // Without any old keys, Use default on a kind with nothing of its own changes nothing.
    QTemporaryDir tmp;
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    {
        QFile f(cfgPath);
        expect(f.open(QIODevice::WriteOnly), QStringLiteral("write plain config"));
        f.write("# mine\n");
    }
    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, tmp.filePath(QStringLiteral("theme.toml")), false);
    cfg.setPersistenceEnabled(true);
    expect(!cfg.setLifecycleKindSleep(QStringLiteral("pinned"), QString()), QStringLiteral("Use default with nothing to do is a no-op"));
    cfg.flushPendingWrites();
    QFile f(cfgPath);
    expect(f.open(QIODevice::ReadOnly) && f.readAll() == "# mine\n", QStringLiteral("file untouched"));
}

void testLifecycleKindTablesAndMigration()
{
    QTemporaryDir tmp;
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    {
        // Old keys: exempt_pinned = true and discard_after = "2h". Changing any default migrates both.
        QFile f(cfgPath);
        expect(f.open(QIODevice::WriteOnly), QStringLiteral("write legacy config"));
        f.write("# my settings\n[lifecycle]\nexempt_pinned = true\ndiscard_after = \"2h\"\n");
    }
    RavelConfig cfg(false);
    cfg.loadFromPaths(cfgPath, themePath, false);
    cfg.setPersistenceEnabled(true);
    expect(cfg.lifecycleHasLegacyKeys(), QStringLiteral("legacy lifecycle keys are noticed"));
    expect(cfg.setLifecycleKindSleep(QStringLiteral("essentials"), QStringLiteral("doze")), QStringLiteral("set Essentials to Doze"));
    cfg.flushPendingWrites();
    QString const after = QString::fromUtf8(readRawFile(cfgPath));
    expect(after.contains(QStringLiteral("[lifecycle.essentials]\nsleep = \"doze\""))
            && after.contains(QStringLiteral("[lifecycle.pinned]\nsleep = \"freeze\""))
            && after.contains(QStringLiteral("[lifecycle.today]\nsleep = \"unload\"\nunload_after = \"2h\""))
            && !after.contains(QStringLiteral("exempt_pinned")) && !after.contains(QStringLiteral("discard_after"))
            && after.contains(QStringLiteral("# my settings")),
        QStringLiteral("old keys migrate to [lifecycle.*] tables, comments kept:\n%1").arg(after));
    expect(!cfg.lifecycleHasLegacyKeys(), QStringLiteral("no legacy keys after migrating"));

    expect(cfg.setLifecycleKindSleep(QStringLiteral("today"), QStringLiteral("unload"), QStringLiteral("45m")), QStringLiteral("custom unload time"));
    expect(!cfg.setLifecycleKindSleep(QStringLiteral("today"), QStringLiteral("unload"), QStringLiteral("9d")), QStringLiteral("more than 7 days is refused"));
    expect(!cfg.setLifecycleKindSleep(QStringLiteral("today"), QStringLiteral("sleepy")), QStringLiteral("unknown level is refused"));
    expect(cfg.setLifecycleKindSleep(QStringLiteral("pinned"), QString()), QStringLiteral("Use default clears the table"));
    cfg.setLifecycleNotificationsDoze(false);
    cfg.flushPendingWrites();
    QString const after2 = QString::fromUtf8(readRawFile(cfgPath));
    expect(after2.contains(QStringLiteral("unload_after = \"45m\"")) && !after2.contains(QStringLiteral("[lifecycle.pinned]"))
            && after2.contains(QStringLiteral("notifications_doze = false")),
        QStringLiteral("kind writes and Use default:\n%1").arg(after2));

    RavelConfig reloaded(false);
    reloaded.loadFromPaths(cfgPath, themePath, false);
    expect(reloaded.lastConfigValid() && reloaded.lifecycleKindSleep(QStringLiteral("essentials")) == QStringLiteral("doze")
            && reloaded.lifecycleKindUnloadAfter(QStringLiteral("today")) == QStringLiteral("45m")
            && reloaded.lifecycleKindSleep(QStringLiteral("pinned")).isEmpty() && !reloaded.lifecycleNotificationsDoze(),
        QStringLiteral("the tables round-trip from disk"));

    cfg.resetCategory(QStringLiteral("lifecycle"));
    cfg.flushPendingWrites();
    QString const after3 = QString::fromUtf8(readRawFile(cfgPath));
    expect(!after3.contains(QStringLiteral("[lifecycle.")) && cfg.lifecycleNotificationsDoze(),
        QStringLiteral("Reset Performance clears every sleep table:\n%1").arg(after3));
}
}

// RAV-53: motion.mode "system" + motion.bounce, the desktop's reduce-animations switch, and
// round-trip through the writer and the parser.
void testMotionConfig()
{
    RavelConfig def(false);
    expect(def.motionMode() == QStringLiteral("system"), QStringLiteral("RAV-53: default motion.mode is system"));
    expect(def.motionBounce() == QStringLiteral("subtle"), QStringLiteral("RAV-53: default motion.bounce is subtle"));
    expect(def.effectiveMotionMode() == QStringLiteral("full"), QStringLiteral("RAV-53: system with an unknown desktop resolves to full"));
    def.setOsAnimationsEnabled(false);
    expect(def.effectiveMotionMode() == QStringLiteral("reduced") && def.desktopReducesMotion(),
        QStringLiteral("RAV-53: system follows a desktop that turns animations off (live)"));
    def.setOsAnimationsEnabled(true);
    expect(def.effectiveMotionMode() == QStringLiteral("full") && !def.desktopReducesMotion(),
        QStringLiteral("RAV-53: system follows the desktop back to full"));
    def.setOsAnimationsEnabled(false);
    def.setMotionMode(QStringLiteral("full"));
    expect(def.effectiveMotionMode() == QStringLiteral("full"), QStringLiteral("RAV-53: explicit full beats a reducing desktop"));
    def.setMotionMode(QStringLiteral("off"));
    expect(def.effectiveMotionMode() == QStringLiteral("off"), QStringLiteral("RAV-53: explicit off stays off"));
    def.setMotionMode(QStringLiteral("system"));
    expect(def.effectiveMotionMode() == QStringLiteral("reduced"), QStringLiteral("RAV-53: back to system follows the desktop again"));
    def.setMotionBounce(QStringLiteral("wobbly"));
    expect(def.motionBounce() == QStringLiteral("subtle"), QStringLiteral("RAV-53: setMotionBounce ignores an unknown level"));
    for (QString const& level : { QStringLiteral("none"), QStringLiteral("playful"), QStringLiteral("subtle") }) {
        def.setMotionBounce(level);
        expect(def.motionBounce() == level, QStringLiteral("RAV-53: setMotionBounce(%1) switches live").arg(level));
    }

    RavelConfig parsed(false);
    expect(parsed.loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"full\"\n"))
            && parsed.motionMode() == QStringLiteral("full") && parsed.motionBounce() == QStringLiteral("subtle"),
        QStringLiteral("RAV-53: an existing mode = \"full\" keeps Full"));
    expect(parsed.loadFromTomlStrings(QStringLiteral("[motion]\nmode = \"system\"\nbounce = \"none\"\n"))
            && parsed.motionMode() == QStringLiteral("system") && parsed.motionBounce() == QStringLiteral("none"),
        QStringLiteral("RAV-53: parses mode = system and bounce = none"));
    expect(parsed.loadFromTomlStrings(QStringLiteral("[sidebar]\nwidth = 300\n"))
            && parsed.motionMode() == QStringLiteral("system") && parsed.motionBounce() == QStringLiteral("subtle"),
        QStringLiteral("RAV-53: a missing [motion] means system + subtle"));
    expect(parsed.loadFromTomlStrings(QStringLiteral("[motion]\nbounce = \"playful\"\n")),
        QStringLiteral("RAV-53: bounce = playful parses"));
    expect(!parsed.loadFromTomlStrings(QStringLiteral("[motion]\nbounce = \"boing\"\n"))
            && parsed.lastConfigError().contains(QStringLiteral("invalid motion.bounce 'boing'"))
            && parsed.motionBounce() == QStringLiteral("subtle"),
        QStringLiteral("RAV-53: an invalid motion.bounce fails validation, reports it, and keeps subtle"));

    // Writer round-trip: setters -> file -> a fresh parser.
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("RAV-53: temp dir for motion round-trip"));
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    for (QString const& mode : { QStringLiteral("system"), QStringLiteral("reduced") }) {
        for (QString const& level : { QStringLiteral("none"), QStringLiteral("subtle"), QStringLiteral("playful") }) {
            QFile::remove(cfgPath);
            RavelConfig writer(false);
            writer.loadFromPaths(cfgPath, themePath, false);
            writer.setPersistenceEnabled(true);
            writer.setMotionMode(mode == QStringLiteral("system") ? QStringLiteral("full") : mode);
            writer.setMotionMode(mode);
            writer.setMotionBounce(level == QStringLiteral("subtle") ? QStringLiteral("none") : level);
            writer.setMotionBounce(level);
            writer.flushPendingWrites();
            RavelConfig reader(false);
            reader.loadFromPaths(cfgPath, themePath, false);
            expect(reader.lastConfigValid() && reader.motionMode() == mode && reader.motionBounce() == level,
                QStringLiteral("RAV-53: motion %1 / bounce %2 round-trips through config.toml (got %3 / %4)")
                    .arg(mode, level, reader.motionMode(), reader.motionBounce()));
        }
    }
    RavelConfig resetter(false);
    resetter.loadFromPaths(cfgPath, themePath, false);
    resetter.setPersistenceEnabled(true);
    resetter.resetCategory(QStringLiteral("appearance"));
    resetter.flushPendingWrites();
    expect(resetter.motionMode() == QStringLiteral("system") && resetter.motionBounce() == QStringLiteral("subtle"),
        QStringLiteral("RAV-53: resetCategory(appearance) restores system + subtle"));
}

void testPrivacyConfig()
{
    RavelConfig def(false);
    expect(def.privacyBlockAdsAndTrackers()
            && def.privacyHideCookiePopups()
            && !def.privacyUpdateListsDaily()
            && def.privacyAllowedSites().isEmpty(),
        QStringLiteral("RAV-71: [privacy] defaults block ads & cookies on, daily updates off, empty allow list"));

    RavelConfig parsed(false);
    expect(parsed.loadFromTomlStrings(QStringLiteral(
               "[privacy]\n"
               "block_ads_and_trackers = false\n"
               "hide_cookie_popups = false\n"
               "update_lists_daily = true\n"
               "allowed_sites = [\"Example.COM\", \"www.news.example.com\", \"example.com\", \"192.168.1.10\", \"localhost\"]\n"))
            && !parsed.privacyBlockAdsAndTrackers()
            && !parsed.privacyHideCookiePopups()
            && parsed.privacyUpdateListsDaily()
            && parsed.privacyAllowedSites() == QStringList({
                   QStringLiteral("example.com"),
                   QStringLiteral("www.news.example.com"),
                   QStringLiteral("192.168.1.10"),
                   QStringLiteral("localhost"),
               }),
        QStringLiteral("RAV-71: [privacy] parses booleans, preserves www/IPv4/localhost, normalizes & dedupes"));

    expect(RavelConfig::siteHostForPrivacyUrl(QStringLiteral("https://WWW.Example.com/article?a=1"))
            == QStringLiteral("www.example.com"),
        QStringLiteral("RAV-71: siteHostForPrivacyUrl preserves www. for exact host matching"));
    expect(RavelConfig::siteHostForPrivacyUrl(QStringLiteral("http://127.0.0.1:45678/page"))
            == QStringLiteral("127.0.0.1"),
        QStringLiteral("RAV-71: siteHostForPrivacyUrl extracts IPv4 host even with port"));
    expect(RavelConfig::siteHostForPrivacyUrl(QStringLiteral("ravel://settings")).isEmpty(),
        QStringLiteral("RAV-71: siteHostForPrivacyUrl returns empty for non-http(s) URLs"));

    for (QString const& badToml : {
             QStringLiteral("[privacy]\nblock_ads_and_trackers = \"yes\"\n"),
             QStringLiteral("[privacy]\nhide_cookie_popups = 1\n"),
             QStringLiteral("[privacy]\nupdate_lists_daily = \"true\"\n"),
             QStringLiteral("[privacy]\nallowed_sites = [\"*.example.com\"]\n"),
             QStringLiteral("[privacy]\nallowed_sites = [\"example.com:8443\"]\n"),
             QStringLiteral("[privacy]\nallowed_sites = [\"https://example.com\"]\n"),
             QStringLiteral("[privacy]\nallowed_sites = [\"co.uk\"]\n"),
             QStringLiteral("[privacy]\nallowed_sites = [\"256.1.1.1\"]\n"),
             QStringLiteral("[privacy]\nallowed_sites = [\"192.168.01.10\"]\n"),
         }) {
        expect(!parsed.loadFromTomlStrings(badToml),
            QStringLiteral("RAV-71: rejects invalid [privacy] config: %1").arg(badToml.trimmed()));
    }

    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("RAV-71: temp dir valid for privacy round-trip"));
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    expect(RavelConfig::loadPrivacySettingsFromFile(cfgPath) == RavelConfig::PrivacySettings {},
        QStringLiteral("RAV-71: loadPrivacySettingsFromFile returns defaults when file missing"));

    RavelConfig writer(false);
    writer.loadFromPaths(cfgPath, themePath, false);
    writer.setPersistenceEnabled(true);
    writer.setPrivacyBlockAdsAndTrackers(false);
    writer.setPrivacyHideCookiePopups(false);
    writer.setPrivacyUpdateListsDaily(true);
    expect(writer.setPrivacySiteAllowed(QStringLiteral("www.Example.com"), true),
        QStringLiteral("RAV-71: setPrivacySiteAllowed inserts normalized site"));
    expect(!writer.setPrivacySiteAllowed(QStringLiteral("*.example.com"), true),
        QStringLiteral("RAV-71: setPrivacySiteAllowed rejects wildcard"));
    expect(writer.isPrivacySiteAllowed(QStringLiteral("WWW.EXAMPLE.COM")),
        QStringLiteral("RAV-71: isPrivacySiteAllowed matches case-insensitively"));
    writer.flushPendingWrites();

    RavelConfig reader(false);
    reader.loadFromPaths(cfgPath, themePath, false);
    expect(reader.lastConfigValid()
            && !reader.privacyBlockAdsAndTrackers()
            && !reader.privacyHideCookiePopups()
            && reader.privacyUpdateListsDaily()
            && reader.privacyAllowedSites() == QStringList({ QStringLiteral("www.example.com") }),
        QStringLiteral("RAV-71: [privacy] persists and reloads across instances"));
    expect(RavelConfig::loadPrivacySettingsFromFile(cfgPath) == reader.privacySettings(),
        QStringLiteral("RAV-71: loadPrivacySettingsFromFile matches RavelConfig instance"));

    writer.resetCategory(QStringLiteral("page:privacy"));
    writer.flushPendingWrites();
    expect(writer.privacyBlockAdsAndTrackers()
            && writer.privacyHideCookiePopups()
            && !writer.privacyUpdateListsDaily()
            && writer.privacyAllowedSites().isEmpty(),
        QStringLiteral("RAV-71: resetCategory(page:privacy) restores defaults"));
}

void testScrollingConfig()
{
    RavelConfig def(false);
    expect(def.scrollingSmooth() && def.effectiveSmoothScrolling(),
        QStringLiteral("RAV-85: default scrolling.smooth and effectiveSmoothScrolling are true"));

    RavelConfig parsed(false);
    expect(parsed.loadFromTomlStrings(QStringLiteral("[scrolling]\nsmooth = false\n"))
            && !parsed.scrollingSmooth()
            && !parsed.effectiveSmoothScrolling(),
        QStringLiteral("RAV-85: parses [scrolling] smooth = false"));
    expect(parsed.loadFromTomlStrings(QStringLiteral("[scrolling]\nsmooth = true\n"))
            && parsed.scrollingSmooth()
            && parsed.effectiveSmoothScrolling(),
        QStringLiteral("RAV-85: parses [scrolling] smooth = true"));

    expect(parsed.loadFromTomlStrings(QStringLiteral("[scrolling]\nsmooth = false\nfuture_curve = \"linear\"\n"))
            && parsed.lastConfigValid()
            && !parsed.scrollingSmooth()
            && parsed.configWarnings().contains(QStringLiteral("scrolling.future_curve")),
        QStringLiteral("RAV-85: unknown key in [scrolling] warns and keeps smooth = false"));

    for (QString const& badToml : {
             QStringLiteral("[scrolling]\nsmooth = \"false\"\n"),
             QStringLiteral("[scrolling]\nsmooth = 1\n"),
         }) {
        expect(!parsed.loadFromTomlStrings(badToml),
            QStringLiteral("RAV-85: rejects wrong type in [scrolling]: %1").arg(badToml.trimmed()));
    }

    // Reduced motion / Motion off turns effectiveSmoothScrolling off without overwriting saved preference.
    RavelConfig live(false);
    live.setMotionMode(QStringLiteral("reduced"));
    expect(live.scrollingSmooth() && !live.effectiveSmoothScrolling(),
        QStringLiteral("RAV-85: reduced motion turns effectiveSmoothScrolling off and preserves scrollingSmooth"));
    live.setMotionMode(QStringLiteral("off"));
    expect(live.scrollingSmooth() && !live.effectiveSmoothScrolling(),
        QStringLiteral("RAV-85: motion off turns effectiveSmoothScrolling off and preserves scrollingSmooth"));
    live.setMotionMode(QStringLiteral("system"));
    live.setOsAnimationsEnabled(false);
    expect(live.scrollingSmooth() && !live.effectiveSmoothScrolling(),
        QStringLiteral("RAV-85: system reduced motion turns effectiveSmoothScrolling off live"));
    live.setOsAnimationsEnabled(true);
    expect(live.scrollingSmooth() && live.effectiveSmoothScrolling(),
        QStringLiteral("RAV-85: system full motion restores effectiveSmoothScrolling live"));
    live.setMotionMode(QStringLiteral("full"));
    live.setScrollingSmooth(false);
    expect(!live.scrollingSmooth() && !live.effectiveSmoothScrolling(),
        QStringLiteral("RAV-85: full motion with scrolling.smooth=false turns effectiveSmoothScrolling off"));

    // Disk round-trip and resetCategory.
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("RAV-85: temp dir valid for scrolling round-trip"));
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));
    RavelConfig writer(false);
    writer.loadFromPaths(cfgPath, themePath, false);
    writer.setPersistenceEnabled(true);
    writer.setScrollingSmooth(false);
    writer.flushPendingWrites();
    QString const disk = QString::fromUtf8(readRawFile(cfgPath));
    expect(disk.contains(QStringLiteral("[scrolling]")) && disk.contains(QStringLiteral("smooth = false")),
        QStringLiteral("RAV-85: writes [scrolling] smooth = false to disk:\n%1").arg(disk));

    RavelConfig reader(false);
    reader.loadFromPaths(cfgPath, themePath, false);
    expect(reader.lastConfigValid() && !reader.scrollingSmooth() && !reader.effectiveSmoothScrolling(),
        QStringLiteral("RAV-85: reloads [scrolling] smooth = false from disk"));

    writer.resetCategory(QStringLiteral("page:general"));
    writer.flushPendingWrites();
    expect(writer.scrollingSmooth() && writer.effectiveSmoothScrolling(),
        QStringLiteral("RAV-85: resetCategory(page:general) restores scrollingSmooth = true"));

    writer.setScrollingSmooth(false);
    writer.flushPendingWrites();
    writer.resetCategory(QStringLiteral("scrolling"));
    writer.flushPendingWrites();
    expect(writer.scrollingSmooth() && writer.effectiveSmoothScrolling(),
        QStringLiteral("RAV-85: resetCategory(scrolling) restores scrollingSmooth = true"));
}

void testPeekLinkRoutingConfig()
{
    QTemporaryDir tmp;
    expect(tmp.isValid(), QStringLiteral("RAV-113: temp dir valid"));
    QString const cfgPath = tmp.filePath(QStringLiteral("config.toml"));
    QString const themePath = tmp.filePath(QStringLiteral("theme.toml"));

    RavelConfig writer(false);
    writer.loadFromPaths(cfgPath, themePath, false);
    writer.setPersistenceEnabled(true);

    writer.setPeekNewTabLinks(false);
    writer.setPeekPinnedLinks(QStringLiteral("normal"));
    writer.setPeekTabLinks(QStringLiteral("peek"));
    expect(writer.setPeekSiteOverrideForUrl(QStringLiteral("https://www.example.com/feed"), QStringLiteral("normal")),
        QStringLiteral("RAV-113: set peek site override for www.example.com"));
    expect(writer.setPeekSiteOverrideForUrl(QStringLiteral("http://127.0.0.1:9000/page"), QStringLiteral("peek")),
        QStringLiteral("RAV-113: set peek site override for 127.0.0.1"));
    expect(!writer.setPeekSiteOverrideForUrl(QStringLiteral("about:blank"), QStringLiteral("peek")),
        QStringLiteral("RAV-113: reject non-web URL override"));
    writer.flushPendingWrites();

    QString const text = QString::fromUtf8(readRawFile(cfgPath));
    expect(text.contains(QStringLiteral("[peek]"))
            && text.contains(QStringLiteral("new_tab_links = false"))
            && text.contains(QStringLiteral("pinned_links = \"normal\""))
            && text.contains(QStringLiteral("tab_links = \"peek\""))
            && text.contains(QStringLiteral("[peek.sites]"))
            && text.contains(QStringLiteral("\"example.com\" = \"normal\""))
            && text.contains(QStringLiteral("\"127.0.0.1\" = \"peek\"")),
        QStringLiteral("RAV-113: config.toml persists [peek] and [peek.sites] cleanly:\n%1").arg(text));

    RavelConfig reader(false);
    reader.loadFromPaths(cfgPath, themePath, false);
    expect(reader.lastConfigValid()
            && !reader.peekNewTabLinks()
            && reader.peekPinnedLinks() == QStringLiteral("normal")
            && reader.peekTabLinks() == QStringLiteral("peek")
            && reader.peekSiteOverrideForUrl(QStringLiteral("https://news.example.com/a")) == QStringLiteral("normal")
            && reader.peekSiteOverrideForUrl(QStringLiteral("http://127.0.0.1:4321/x")) == QStringLiteral("peek"),
        QStringLiteral("RAV-113: reloaded config matches written [peek] link settings"));

    expect(writer.setPeekSiteOverrideForUrl(QStringLiteral("https://example.com/"), QStringLiteral("default")),
        QStringLiteral("RAV-113: clear example.com override"));
    expect(writer.setPeekSiteOverrideForUrl(QStringLiteral("http://127.0.0.1:9000/"), QStringLiteral("default")),
        QStringLiteral("RAV-113: clear 127.0.0.1 override"));
    writer.flushPendingWrites();

    QString const clearedText = QString::fromUtf8(readRawFile(cfgPath));
    expect(!clearedText.contains(QStringLiteral("[peek.sites]")),
        QStringLiteral("RAV-113: empty [peek.sites] header is removed:\n%1").arg(clearedText));
}

void testSelectionSearchAndWebAddressHelpers()
{
    // normalizeSearchQuery: trims, collapses newlines/tabs/spaces, strips control/bidi/invisible, keeps ZWJ emoji.
    QString messy = QStringLiteral("  Three\n\tFingers   ");
    messy += QChar(0x202E);
    messy += QChar(0x200B);
    messy += QStringLiteral("Lookout");
    messy += QChar(0x07);
    messy += QStringLiteral("  ");
    expect(RavelConfig::normalizeSearchQuery(messy) == QStringLiteral("Three Fingers Lookout"),
        QStringLiteral("RAV-123: normalizeSearchQuery collapses whitespace and strips control/bidi/invisible chars"));

    QString const zwjFamily = QString::fromUtf8("hi \xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7");
    expect(RavelConfig::normalizeSearchQuery(zwjFamily) == zwjFamily,
        QStringLiteral("RAV-123: normalizeSearchQuery preserves ZWJ emoji sequences"));

    // shortenForLabel: exact length unchanged, long text cuts at a nearby word boundary with ellipsis.
    expect(RavelConfig::shortenForLabel(QStringLiteral("Three Fingers Lookout"), 24)
            == QStringLiteral("Three Fingers Lookout"),
        QStringLiteral("RAV-123: shortenForLabel leaves short text unchanged"));
    QString const shortened = RavelConfig::shortenForLabel(
        QStringLiteral("Three Fingers Lookout trailhead north cascades"), 24);
    expect(shortened == QStringLiteral("Three Fingers Lookout\u2026"),
        QStringLiteral("RAV-123: shortenForLabel cuts at last nearby space: '%1'").arg(shortened));
    expect(RavelConfig::shortenForLabel(QStringLiteral("Three Fingers Lookout trailhead"), 22)
            == QStringLiteral("Three Fingers Lookout\u2026"),
        QStringLiteral("RAV-123: shortenForLabel preserves exact word boundary before ellipsis"));
    expect(RavelConfig::shortenForLabel(QStringLiteral("hi supercalifragilisticexpialidocious"), 24)
            == QStringLiteral("hi supercalifragilistic\u2026"),
        QStringLiteral("RAV-123: shortenForLabel falls back to mid-word cut when space is too far back"));
    QString const spaceless = RavelConfig::shortenForLabel(QStringLiteral("https://example.com/abcdefghijklmnop"), 24);
    expect(spaceless.endsWith(QChar(0x2026)) && spaceless.size() == 24,
        QStringLiteral("RAV-123: shortenForLabel trims spaceless URLs at limit: '%1'").arg(spaceless));

    // searchActionLabelFor: all built-in engines, valid custom host, invalid custom fallback, truncation.
    expect(RavelConfig::searchActionLabelFor(QStringLiteral("kagi"), QString(), QStringLiteral("Three Fingers Lookout"), 24)
            == QStringLiteral("Search Kagi for \u201CThree Fingers Lookout\u201D"),
        QStringLiteral("RAV-123: searchActionLabelFor formats Kagi label with typographic quotes"));
    expect(RavelConfig::searchActionLabelFor(QStringLiteral("google"), QString(), QStringLiteral("rust"), 24)
            == QStringLiteral("Search Google for \u201Crust\u201D"),
        QStringLiteral("RAV-123: searchActionLabelFor formats Google label"));
    expect(RavelConfig::searchActionLabelFor(QStringLiteral("brave"), QString(), QStringLiteral("rust"), 24)
            == QStringLiteral("Search Brave Search for \u201Crust\u201D"),
        QStringLiteral("RAV-123: searchActionLabelFor formats Brave Search label"));
    expect(RavelConfig::searchActionLabelFor(QStringLiteral("startpage"), QString(), QStringLiteral("rust"), 24)
            == QStringLiteral("Search Startpage for \u201Crust\u201D"),
        QStringLiteral("RAV-123: searchActionLabelFor formats Startpage label"));
    expect(RavelConfig::searchActionLabelFor(QStringLiteral("perplexity"), QString(), QStringLiteral("rust"), 24)
            == QStringLiteral("Search Perplexity for \u201Crust\u201D"),
        QStringLiteral("RAV-123: searchActionLabelFor formats Perplexity label"));
    expect(RavelConfig::searchActionLabelFor(QStringLiteral("duckduckgo"), QString(), QStringLiteral("rust"), 24)
            == QStringLiteral("Search DuckDuckGo for \u201Crust\u201D"),
        QStringLiteral("RAV-123: searchActionLabelFor formats DuckDuckGo label"));
    expect(RavelConfig::searchActionLabelFor(
               QStringLiteral("custom"),
               QStringLiteral("https://search.example.org/q?text=%s"),
               QStringLiteral("linux"),
               24)
            == QStringLiteral("Search search.example.org for \u201Clinux\u201D"),
        QStringLiteral("RAV-123: searchActionLabelFor uses valid custom host"));
    expect(RavelConfig::searchActionLabelFor(
               QStringLiteral("custom"),
               QStringLiteral("javascript:alert(1)"),
               QStringLiteral("linux"),
               24)
            == QStringLiteral("Search DuckDuckGo for \u201Clinux\u201D"),
        QStringLiteral("RAV-123: searchActionLabelFor falls back to DuckDuckGo for invalid custom template"));

    // searchUrlForQuery: ALWAYS returns search URL (never treats domains, URLs, ?, or unsafe strings as direct nav).
    QString const kagiTpl = RavelConfig::searchTemplateForEngine(QStringLiteral("kagi"));
    expect(RavelConfig::searchUrlForQuery(QStringLiteral("example.com"), kagiTpl)
            == QStringLiteral("https://kagi.com/search?q=example.com"),
        QStringLiteral("RAV-123: searchUrlForQuery searches domain names instead of navigating"));
    expect(RavelConfig::searchUrlForQuery(QStringLiteral("?foo bar"), kagiTpl)
            == QStringLiteral("https://kagi.com/search?q=%3Ffoo%20bar"),
        QStringLiteral("RAV-123: searchUrlForQuery keeps leading question mark encoded"));
    expect(RavelConfig::searchUrlForQuery(QStringLiteral("javascript:alert(1)"), kagiTpl)
            == QStringLiteral("https://kagi.com/search?q=javascript%3Aalert%281%29"),
        QStringLiteral("RAV-123: searchUrlForQuery safely encodes javascript: string as search"));
    expect(RavelConfig::searchUrlForQuery(QStringLiteral("   \n\t  "), kagiTpl).isEmpty(),
        QStringLiteral("RAV-123: searchUrlForQuery returns empty for whitespace-only text"));

    // extractNavigableWebUrl: valid addresses vs rejected non-URLs/emails/unsafe schemes.
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("example.com"))
            == QStringLiteral("https://example.com"),
        QStringLiteral("RAV-123: bare domain accepted with https://"));
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("https://www.example.com/docs?a=1"))
            == QStringLiteral("https://www.example.com/docs?a=1"),
        QStringLiteral("RAV-123: explicit https URL accepted"));
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("http://127.0.0.1:8080/health"))
            == QStringLiteral("http://127.0.0.1:8080/health"),
        QStringLiteral("RAV-123: loopback IP with port accepted"));
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("localhost:3000/app"))
            == QStringLiteral("http://localhost:3000/app"),
        QStringLiteral("RAV-123: localhost with port accepted"));
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("[::1]:8080/status"))
            == QStringLiteral("http://[::1]:8080/status"),
        QStringLiteral("RAV-123: bracketed IPv6 loopback accepted"));
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("https://evil.com\\@bank.com/"))
            .isEmpty(),
        QStringLiteral("RAV-123: backslash userinfo spoofing rejected"));
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("www.example.museum"))
            == QStringLiteral("https://www.example.museum"),
        QStringLiteral("RAV-123: schemeless www. domain accepted even with uncommon TLD"));
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("https://docs.example.md"))
            == QStringLiteral("https://docs.example.md"),
        QStringLiteral("RAV-123: explicit https URL accepted even with .md TLD"));
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("nixos.org"))
            == QStringLiteral("https://nixos.org"),
        QStringLiteral("RAV-123: common TLD .org accepted without scheme"));
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("crates.io"))
            == QStringLiteral("https://crates.io"),
        QStringLiteral("RAV-123: common TLD .io accepted without scheme"));
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("web.dev"))
            == QStringLiteral("https://web.dev"),
        QStringLiteral("RAV-123: common TLD .dev accepted without scheme"));
    expect(RavelConfig::extractNavigableWebUrl(QStringLiteral("bbc.co.uk"))
            == QStringLiteral("https://bbc.co.uk"),
        QStringLiteral("RAV-123: common TLD .uk accepted without scheme"));

    QString const url2048 = QStringLiteral("https://example.com/") + QString(2028, QLatin1Char('a'));
    QString const url2050 = QStringLiteral("https://example.com/") + QString(2030, QLatin1Char('a'));
    QString const url3000 = QStringLiteral("https://example.com/") + QString(3000, QLatin1Char('a'));
    QString const schemelessTooLong = QStringLiteral("example.com/") + QString(2033, QLatin1Char('a'));
    QString const exact2048Out = RavelConfig::extractNavigableWebUrl(url2048);
    expect(exact2048Out == url2048
            && RavelConfig::extractNavigableWebUrl(exact2048Out) == exact2048Out
            && !RavelConfig::formatOpenAddressLabel(exact2048Out, 28).isEmpty(),
        QStringLiteral("RAV-123: exact 2048-char URL accepted and idempotent"));
    expect(RavelConfig::extractNavigableWebUrl(url2050).isEmpty()
            && RavelConfig::extractNavigableWebUrl(url3000).isEmpty()
            && RavelConfig::extractNavigableWebUrl(schemelessTooLong).isEmpty(),
        QStringLiteral("RAV-123: over-long or scheme-prepended >2048 URLs rejected instead of truncated"));

    for (QString const& rejected : {
             QStringLiteral(""),
             QStringLiteral("localhost"),
             QStringLiteral("Three Fingers Lookout"),
             QStringLiteral("reader@example.com"),
             QStringLiteral("https://user:pass@example.com/"),
             QStringLiteral("javascript:alert(1)"),
             QStringLiteral("file:///etc/passwd"),
             QStringLiteral("data:text/html,hi"),
             QStringLiteral("about:settings"),
             QStringLiteral("ravel://settings"),
             QStringLiteral("mailto:user@example.com"),
             QStringLiteral("std::vector"),
             QStringLiteral("foo:bar"),
             QStringLiteral("README.md"),
             QStringLiteral("node.js"),
             QStringLiteral("file.tar.gz"),
             QStringLiteral("main.rs"),
             QStringLiteral("changelog.py"),
             QStringLiteral("cloud-test.sh"),
             QStringLiteral("config.toml"),
             QStringLiteral("foo.cc"),
             QStringLiteral("libfoo.so"),
             QStringLiteral("archive.zip"),
             QStringLiteral("installer.run"),
             QStringLiteral("www.md"),
             QStringLiteral("www.js"),
             QStringLiteral("exam\x07ple.com"),
         }) {
        expect(RavelConfig::extractNavigableWebUrl(rejected).isEmpty(),
            QStringLiteral("RAV-123: extractNavigableWebUrl rejects '%1'").arg(rejected));
    }

    // formatOpenAddressLabel: strips www., hides default ports, truncates long paths with ellipsis.
    expect(RavelConfig::formatOpenAddressLabel(QStringLiteral("https://www.example.com/"), 28)
            == QStringLiteral("Open \u201Cexample.com\u201D"),
        QStringLiteral("RAV-123: formatOpenAddressLabel strips www. and trailing slash"));
    expect(RavelConfig::formatOpenAddressLabel(QStringLiteral("http://127.0.0.1:8080/status"), 28)
            == QStringLiteral("Open \u201C127.0.0.1:8080/status\u201D"),
        QStringLiteral("RAV-123: formatOpenAddressLabel keeps non-default port and path"));
    QString const longOpen = RavelConfig::formatOpenAddressLabel(
        QStringLiteral("https://example.com/very/long/path/that/exceeds/limit"), 24);
    expect(longOpen.startsWith(QStringLiteral("Open \u201C")) && longOpen.endsWith(QStringLiteral("\u2026\u201D")),
        QStringLiteral("RAV-123: formatOpenAddressLabel truncates long addresses with ellipsis: '%1'").arg(longOpen));
    expect(RavelConfig::formatOpenAddressLabel(QStringLiteral("javascript:alert(1)")).isEmpty(),
        QStringLiteral("RAV-123: formatOpenAddressLabel returns empty for unsafe URLs"));
}

// RAV-195: which name the shell's font resolver is asked for. "Inter" as the default means the copy
// that comes with Ravel; written by the person, it means the Inter they installed.
void testUiFontFamilyTellsASettingFromTheDefault()
{
    RavelConfig cfg(false);
    expect(cfg.uiFontFamily() == QStringLiteral("Inter"), QStringLiteral("RAV-195: without a resolver the setting is used as it is"));
    cfg.setUiFontResolver([](QString const& name) { return QStringLiteral("<%1>").arg(name); });
    expect(cfg.uiFontFamily() == QStringLiteral("<>"), QStringLiteral("RAV-195: no font set asks for the bundled one"));
    expect(cfg.loadFromTomlStrings(QStringLiteral("[theme]\nfont_family = \"\"\n")) && cfg.uiFontFamily() == QStringLiteral("<>"),
        QStringLiteral("RAV-195: an empty font setting asks for the bundled one"));
    expect(cfg.loadFromTomlStrings(QStringLiteral("[theme]\nfont_family = \"Inter\"\n")) && cfg.uiFontFamily() == QStringLiteral("<Inter>"),
        QStringLiteral("RAV-195: Inter written by the person is passed on"));
    expect(cfg.loadFromTomlStrings(QStringLiteral("[theme]\nfont_family = \"Noto Sans\"\n")) && cfg.uiFontFamily() == QStringLiteral("<Noto Sans>"),
        QStringLiteral("RAV-195: any other font setting is passed on"));
    expect(cfg.loadFromTomlStrings(QString(), QStringLiteral("[font]\nfamily = \"Cantarell\"\n")) && cfg.uiFontFamily() == QStringLiteral("<Cantarell>"),
        QStringLiteral("RAV-195: a font in theme.toml is passed on: %1").arg(cfg.uiFontFamily()));
}

void testFix04AddressRoutingAndPasteGuard()
{
    RavelConfig cfg(false);
    // ROUTE-01: Sensitive local paths, credentials, and non-web schemes NEVER leak to external search.
    for (QString const& sensitive : {
             QStringLiteral("/etc/passwd"),
             QStringLiteral("/home/user/secret.txt"),
             QStringLiteral("~/taxes.pdf"),
             QStringLiteral("~"),
             QStringLiteral("./local.sh"),
             QStringLiteral("../parent.env"),
             QStringLiteral("admin:hunter2@192.168.1.1/login"),
             QStringLiteral("ftp://internal.corp/dump"),
         }) {
        expect(RavelConfig::isSensitiveNonSearchInput(sensitive),
            QStringLiteral("ROUTE-01: isSensitiveNonSearchInput flags '%1'").arg(sensitive));
        expect(cfg.resolveAddressInput(sensitive).isEmpty(),
            QStringLiteral("ROUTE-01: resolveAddressInput never sends '%1' to search engine").arg(sensitive));
    }
    // file:// with spaces & LAN host:port/path route locally instead of searching.
    auto const fileJudge = RavelConfig::judgeTypedText(QStringLiteral("file:///home/u/My File.pdf"));
    expect(fileJudge.kind == RavelConfig::TypedTextKind::InternalAddress
            && fileJudge.url == QStringLiteral("file:///home/u/My%20File.pdf"),
        QStringLiteral("ROUTE-01: file:// URL with spaces stays InternalAddress (got '%1')").arg(fileJudge.url));
    auto const lanJudge = RavelConfig::judgeTypedText(QStringLiteral("nas:8080/status"));
    expect(lanJudge.kind == RavelConfig::TypedTextKind::Address
            && lanJudge.url == QStringLiteral("http://nas:8080/status"),
        QStringLiteral("ROUTE-01: single-label host:port/path routes to http:// (got '%1')").arg(lanJudge.url));
    // ROUTE-02: custom search URL bounds (<= 1024 Unicode scalar values, exactly one %s).
    expect(!RavelConfig::isValidSearchCustomUrl(QStringLiteral("https://search.example/?q=%s&b=%s")),
        QStringLiteral("ROUTE-02: rejects custom search URL with multiple %s placeholders"));
    expect(!RavelConfig::isValidSearchCustomUrl(QStringLiteral("https://search.example/") + QString(1020, QLatin1Char('a')) + QStringLiteral("?q=%s")),
        QStringLiteral("ROUTE-02: rejects custom search URL exceeding 1024 scalar values"));
    expect(RavelConfig::isValidSearchCustomUrl(QStringLiteral("https://search.example/?q=%s")),
        QStringLiteral("ROUTE-02: accepts valid bounded custom search URL"));
    {
        // Shared Unicode scalar boundary tests (1023, 1024, 1025) matching Rust `ravel-ipc`:
        // BMP multibyte (`é`, U+00E9, 2 UTF-8 bytes, 1 UTF-16 unit, 1 scalar) AND
        // supplementary (`😀`, U+1F600, 4 UTF-8 bytes, 2 UTF-16 units, 1 scalar).
        QString const prefix = QStringLiteral("https://search.example/"); // 23 scalars
        QString const suffix = QStringLiteral("?q=%s"); // 5 scalars (28 total)
        QString const bmpChar = QStringLiteral("\u00E9");
        QString const suppChar = QString::fromUtf8("\xf0\x9f\x98\x80");
        for (auto const& [label, ch] : QVector<QPair<QString, QString>> {
                 { QStringLiteral("BMP-e-acute"), bmpChar },
                 { QStringLiteral("supplementary-emoji"), suppChar },
             }) {
            QString const u1023 = prefix + ch.repeated(1023 - 28) + suffix;
            QString const u1024 = prefix + ch.repeated(1024 - 28) + suffix;
            QString const u1025 = prefix + ch.repeated(1025 - 28) + suffix;
            expect(RavelConfig::isValidSearchCustomUrl(u1023),
                QStringLiteral("ROUTE-02 (%1): 1023 Unicode scalar values accepted").arg(label));
            expect(RavelConfig::isValidSearchCustomUrl(u1024),
                QStringLiteral("ROUTE-02 (%1): 1024 Unicode scalar values accepted").arg(label));
            expect(!RavelConfig::isValidSearchCustomUrl(u1025),
                QStringLiteral("ROUTE-02 (%1): 1025 Unicode scalar values rejected").arg(label));
        }
    }
    // L4-79: paste sanitization strips C0/DEL/C1/BiDi/ALM/U+2028..2029, javascript:/vbscript:,
    // and blocks pasted file:/executable data:.
    expect(RavelConfig::sanitizePastedAddress(QStringLiteral("javascript:alert(1)")) == QStringLiteral("alert(1)"),
        QStringLiteral("L4-79: strips javascript: on paste"));
    expect(RavelConfig::sanitizePastedAddress(QStringLiteral("java\tscript:javascript:alert(1)")) == QStringLiteral("alert(1)"),
        QStringLiteral("L4-79: strips nested/tab-obfuscated javascript: on paste"));
    expect(RavelConfig::sanitizePastedAddress(QStringLiteral("vbscript:msgbox(1)")) == QStringLiteral("msgbox(1)"),
        QStringLiteral("L4-79: strips vbscript: on paste"));
    expect(RavelConfig::sanitizePastedAddress(QStringLiteral("https://example.com/\u0085a\u009Bb\u202Ec\u2066d\u061Ce\u2028f\u2029g"))
            == QStringLiteral("https://example.com/abcdefg"),
        QStringLiteral("L4-79: strips C1, BiDi overrides/isolates, ALM, and Unicode line/paragraph separators on paste"));
    expect(RavelConfig::sanitizePastedAddress(QStringLiteral("file:///etc/passwd")).isEmpty(),
        QStringLiteral("L4-79: blocks pasted file:// URL"));
    expect(RavelConfig::sanitizePastedAddress(QStringLiteral("data:text/html;base64,PHNjcmlwdD4=")).isEmpty(),
        QStringLiteral("L4-79: blocks pasted data:text/html URL"));
    expect(RavelConfig::sanitizePastedAddress(QStringLiteral("https://example.com/a?b=1")) == QStringLiteral("https://example.com/a?b=1"),
        QStringLiteral("L4-79: preserves normal pasted HTTPS URL"));
    expect(RavelConfig::sanitizePastedAddress(QString(5000, QLatin1Char('a'))).size() == 4096,
        QStringLiteral("L4-79: caps pasted address at 4096 chars"));

    // UI-04 / UI-03: classifyTypedInput (used by StartSuggestions.js) stays 100% aligned with
    // judgeTypedText across typed local files, ravel://settings, addresses, and sensitive inputs.
    {
        QVariantMap const settingsInfo = RavelConfig::classifyTypedInput(QStringLiteral("ravel://settings"));
        expect(settingsInfo.value(QStringLiteral("kind")).toString() == QStringLiteral("internal")
                && settingsInfo.value(QStringLiteral("url")).toString() == QStringLiteral("ravel://settings"),
            QStringLiteral("UI-03/UI-04: classifyTypedInput preserves typed ravel://settings"));
        QVariantMap const fileInfo = RavelConfig::classifyTypedInput(QStringLiteral("file:///home/u/doc.pdf"));
        expect(fileInfo.value(QStringLiteral("kind")).toString() == QStringLiteral("internal")
                && fileInfo.value(QStringLiteral("url")).toString() == QStringLiteral("file:///home/u/doc.pdf"),
            QStringLiteral("UI-03/UI-04: classifyTypedInput preserves trusted typed file:// URL"));
        QVariantMap const addrInfo = RavelConfig::classifyTypedInput(QStringLiteral("nas:8080/status"));
        expect(addrInfo.value(QStringLiteral("kind")).toString() == QStringLiteral("address")
                && addrInfo.value(QStringLiteral("url")).toString() == QStringLiteral("http://nas:8080/status"),
            QStringLiteral("UI-04: classifyTypedInput matches judgeTypedText for host:port/path"));
        QVariantMap const sensInfo = RavelConfig::classifyTypedInput(QStringLiteral("/etc/passwd"));
        expect(sensInfo.value(QStringLiteral("kind")).toString() == QStringLiteral("blocked")
                && sensInfo.value(QStringLiteral("url")).toString().isEmpty(),
            QStringLiteral("UI-04: classifyTypedInput marks sensitive non-search local path as blocked"));
        QVariantMap const searchInfo = RavelConfig::classifyTypedInput(QStringLiteral("rust borrow checker"));
        expect(searchInfo.value(QStringLiteral("kind")).toString() == QStringLiteral("search")
                && searchInfo.value(QStringLiteral("url")).toString().isEmpty(),
            QStringLiteral("UI-04: classifyTypedInput marks normal search query"));
    }
}

int main(int argc, char** argv)
{
    QTemporaryDir trustHome;
    if (!trustHome.isValid())
        return 2;
    qputenv("XDG_STATE_HOME", QFile::encodeName(trustHome.path()));
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("ravel-config-writer-tests"));

    testEditorSurgicalUpsertAndComments();
    testEditorCanonicalOrderAndArraysAndCrlf();
    testGoldenFixtureParity();
    testEscapingAndTableDrivenSetters();
    testAtomicPermissionsSymlinksFifoAndOversize();
    testSelfWriteIgnoredAndExternalEditAndInvalidRecovery();
    testBrokenConfigFailsClosedForAutomation();
    testPersistenceDefaultOffAndThemeFilePrecedence();
    testSearchConfigAndAddressResolution();
    testTabHoverCardsConfig();
    testStartPageConfig();
    testSpaceLoginsConfig();
    testReaderConfig();
    testAppearanceStrictness();
    testAutomationSpaceEnabledConfig();
    testAutomationSpaceDefaultsSignedInOff();
    testAutomationSpaceLoginsOffMigration();
    testMotionConfig();
    testScrollingConfig();
    testPrivacyConfig();
    testLifecycleKindTablesAndMigration();
    testUseDefaultKeepsMigratedLegacyMeaning();
    testPeekLinkRoutingConfig();
    testSelectionSearchAndWebAddressHelpers();
    testUiFontFamilyTellsASettingFromTheDefault();
    testFix04AddressRoutingAndPasteGuard();

    if (g_failures > 0) {
        std::cerr << g_failures << " config writer test(s) failed\n";
        return 1;
    }
    std::cout << "All ravel-config-writer-tests passed!\n";
    return 0;
}
