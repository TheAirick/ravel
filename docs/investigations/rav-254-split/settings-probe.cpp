// RAV-254: writes down everything RavelConfig does, so two builds of it can be compared byte for byte.
//
//     settings-probe <words file> <samples folder> <fixtures folder> <empty work folder> <files | values | rest>
//
// Built by compare-settings.sh, once with the old sources and once with the new ones. It knows nothing
// about either: setters and other invokable functions are found through Qt's meta-object, and the values it
// tries are every string literal of the old file. Everything goes to stdout, including what RavelConfig prints
// as warnings, in the order it happens.
#include "config/RavelConfig.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonValue>
#include <QMetaMethod>
#include <QMetaProperty>
#include <QThread>

#include <iostream>
#include <memory>
#include <sys/stat.h>

using namespace Ravel;

static QStringList g_words;
static QString g_work;

static QStringList const kAddresses = {
    "", " ", "example.com", "EXAMPLE.com.", "www.example.com", "*.example.com", "*.com", "co.uk", "www.co.uk", "a.co.uk",
    "github.io", "me.github.io", "localhost", "localhost:3000", "127.0.0.1", "127.0.0.1:99999", "192.168.1.7", "1.2.3.4.5", "999.1.1.1", "[::1]",
    "[::1]:80", "::1", "2001:db8::1", "file.txt", "main.rs", "a b.com", "foo", "foo/bar", "foo.bar/baz?q=1#x", "user@host.com", "http://user:pw@host.com/",
    "https://", "http:///x", "https://example.com", "http://example.com:8080/p/a/t/h?query=1&b=2#frag", "https://accounts.google.com/o/oauth2/v2/auth?client_id=1&redirect_uri=https%3A%2F%2Fapp.example.org%2Fcb",
    "https://www.google.com/url?q=https%3A%2F%2Fwikipedia.org%2Fwiki%2FLinux&sa=D", "https://l.facebook.com/l.php?u=https%3A%2F%2Fexample.org%2Fa&h=1",
    "https://out.reddit.com/t3?url=https%3A%2F%2Fexample.net&token=x", "https://site.example.com/redirect?url=http%3A%2F%2F192.168.0.1%2F", "https://example.com/login?next=https%3A%2F%2Fother.com",
    "https://example.com/go?to=//other.org/x", "https://example.com/away?target=other.org", "https://b\u00fccher.de/\u00fc", "xn--bcher-kva.de", "\u65e5\u672c.jp", "file:///etc/hosts", "data:text/html,hi", "about:blank",
    "ravel://settings/tabs", "javascript:alert(1)", "mailto:a@b.c", "? how to", "?", "what is 1+1", "3.14", "v1.2.3", "node.js", "https://kagi.com/search?q=%s", "http://evil.com/?q=%s", "http://localhost:8080/?q=%s",
    "https://x.com/%s", "http://10.0.0.1/", "https://sub.deep.example.co.uk/x", "\"https://quoted.com\"", "<https://angle.com>", "see https://in.text.com for more", "https://a.com https://b.com", "line\nbreak.com", "tab\tbed.com",
    "a.very.long.host.name.that.goes.on.and.on.example.com/with/a/very/long/path/that/goes/on/and/on/and/on.html?and=a&query=too", "~/Pictures", "~/Down loads/", "/etc/x", "/home/me/up", "~/.ssh", "../x", "/", "Ctrl+J", "asdf", "aabb", "qwertyuiop",
    "#12ab9F", "#12ab9", "1h", "0m", "7d", "8d", "90m", "512mb", "511mb", "128gb", "129gb", "2gb", "Work Space!", "a__b--c", "automation", "Automation ", "personal", "work", "own", "shared", "sandboxed",
};
static QStringList const kSpaces = { "automation", "Automation", "work", "personal", "new-one", "bad key", "", "essentials", "pinned", "today", "actions", "theme", "lifecycle" };

static QString show(QVariant const& v)
{
    if (v.canConvert<QStringList>() && v.typeId() == QMetaType::QStringList)
        return '[' + v.toStringList().join('|') + ']';
    if (v.typeId() == QMetaType::QVariantMap || v.typeId() == QMetaType::QVariantList)
        return QString::fromUtf8(QJsonDocument::fromVariant(QVariantList { v }).toJson(QJsonDocument::Compact));
    if (v.typeId() == QMetaType::Double)
        return QString::number(v.toDouble(), 'g', 17);
    return v.toString();
}

static void say(QString const& s) { std::cout << s.toStdString() << '\n'; }

static QByteArray bytes(QString const& path)
{
    QFile f(path);
    if (!QFileInfo(path).isFile()) // reading a pipe would wait for ever
        return "<none>";
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<none>");
}

static QString hash(QByteArray const& b) { return QString::fromLatin1(QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex().left(16)); }

struct Rig {
    QString dir, config, theme;
    std::unique_ptr<RavelConfig> cfg;
    QStringList signalNames;

    explicit Rig(QString const& name)
    {
        QDir(g_work).removeRecursively();
        dir = g_work + "/case";
        QDir().mkpath(dir);
        config = dir + "/config.toml";
        theme = dir + "/theme.toml";
        cfg = std::make_unique<RavelConfig>(false);
        cfg->setDesktopOpenSuppressedForTesting(true);
        cfg->setPlatformCapabilitiesForTesting(true, false, false);
        auto log = [this](char const* n) { return [this, n] { signalNames << n; }; };
        QObject::connect(cfg.get(), &RavelConfig::configChanged, log("configChanged"));
        QObject::connect(cfg.get(), &RavelConfig::darkModeChanged, log("darkModeChanged"));
        QObject::connect(cfg.get(), &RavelConfig::sidebarWidthChanged, log("sidebarWidthChanged"));
        QObject::connect(cfg.get(), &RavelConfig::sidebarCollapsedChanged, log("sidebarCollapsedChanged"));
        QObject::connect(cfg.get(), &RavelConfig::persistenceStateChanged, log("persistenceStateChanged"));
        QObject::connect(cfg.get(), &RavelConfig::configSaved, log("configSaved"));
        QObject::connect(cfg.get(), &RavelConfig::configReloadWarning, [this](QString const& m) { signalNames << "configReloadWarning(" + m + ')'; });
        say("\n##### " + name);
    }

    QString signalsSince()
    {
        QString const s = signalNames.join(',');
        signalNames.clear();
        return s;
    }

    void put(QString const& name, QByteArray const& content) const
    {
        QFile f(dir + '/' + name);
        QDir().mkpath(QFileInfo(f).absolutePath());
        if (!f.open(QIODevice::WriteOnly) || f.write(content) != content.size())
            qFatal("cannot write %s", qPrintable(name));
    }

    void load(bool watch = false)
    {
        cfg->loadFromPaths(config, theme, watch);
        say("load signals: " + signalsSince());
        cfg->setPersistenceEnabled(true);
        say("persistence signals: " + signalsSince());
    }

    void properties(QString const& when)
    {
        say("-- properties " + when);
        QMetaObject const* mo = cfg->metaObject();
        for (int i = mo->propertyOffset(); i < mo->propertyCount(); ++i)
            say(QString::fromLatin1(mo->property(i).name()) + '=' + show(mo->property(i).read(cfg.get())));
        say("valid=" + QString::number(cfg->lastConfigValid()) + " spaces=" + cfg->configuredAutomationSpaceKeys().join('|')
            + " watched=" + QString::number(cfg->watchedFilesForTesting().size()));
        for (QString const& s : kSpaces)
            say("space " + s + ": " + show(cfg->automationRights(s)) + ' ' + cfg->spaceEffectiveLoginsMode(s) + ' ' + cfg->spaceAutomationAllowedDomains(s).join('|'));
    }

    void save(QString const& what, bool whole = false)
    {
        QString const unsaved = cfg->pendingTomlSnippet();
        cfg->flushPendingWrites();
        QByteArray const b = bytes(config);
        struct stat st {};
        ::stat(QFile::encodeName(config).constData(), &st);
        say("saved after " + what + ": " + hash(b) + ' ' + QString::number(b.size()) + " mode " + QString::number(st.st_mode, 8) + " unsaved " + hash(unsaved.toUtf8())
            + ' ' + cfg->saveState() + " '" + cfg->saveStateMessage() + "' signals " + signalsSince());
        if (whole)
            std::cout << "<<<\n" << b.toStdString() << "\n>>>\n";
    }
};

static bool isSkipped(QByteArray const& name)
{
    return name == "openThemeFile" // would open a real editor
        || name == "ensureNormalTiledWindow" // takes a window
        || name == "flushPendingWrites" || name.contains("ForTesting");
}

static QList<QVariantList> argumentLists(QMetaMethod const& m, bool everything)
{
    auto forType = [&](int type, int place, int count) -> QVariantList {
        QVariantList out;
        auto strings = [&](QStringList const& l) { for (QString const& s : l) out << s; };
        switch (type) {
        case QMetaType::QString:
            if (count == 1)
                strings(g_words + kAddresses);
            else if (count == 2 && place == 0)
                strings(kSpaces + (everything ? kAddresses : QStringList {}));
            else if (count == 2)
                strings(kAddresses + QStringList { "read-only", "full-control", "off", "allowed-only", "public", "peek", "normal", "default", "mode", "accent", "enabled", "disabled" });
            else if (place == 0)
                strings(kSpaces);
            else
                strings({ "", "freeze", "unload", "doze", "always-awake", "1h", "15m", "0m", "x", "https://a.example.com/", "http://127.0.0.1/", "https://example.com" });
            break;
        case QMetaType::Bool: out << true << false << true; break;
        case QMetaType::Int: out << -5 << 0 << 1 << 2 << 6 << 14 << 18 << 20 << 24 << 26 << 27 << 32 << 33 << 100 << 220 << 300 << 419 << 420 << 500 << 600 << 840 << 9999; break;
        case QMetaType::Double: out << -1.0 << 0.0 << 0.333333 << 0.5 << 0.82 << 1.0 << 1.4 << 1.65 << 1.777 << 2.0 << 3.0 << qQNaN(); break;
        case QMetaType::QStringList:
            out << QVariant(QStringList {}) << QVariant(QStringList { "example.com", "b.org", "example.com" }) << QVariant(QStringList { "~/Pictures", "/etc", "/data/x/" }) << QVariant(kAddresses);
            break;
        case QMetaType::QVariantMap:
            out << QVariantMap {} << QVariantMap { { "on", true }, { "space", true }, { "own", true }, { "trust", "full-control" }, { "web", "public" } }
                << QVariantMap { { "on", false }, { "space", false }, { "own", false } } << QVariantMap { { "on", true }, { "own", true }, { "web", "allowed-only" } };
            break;
        default: qFatal("no values for a parameter of %s", m.methodSignature().constData());
        }
        return out;
    };
    QList<QVariantList> lists { {} };
    for (int p = 0; p < m.parameterCount(); ++p) {
        QList<QVariantList> next;
        for (QVariantList const& l : lists)
            for (QVariant const& v : forType(m.parameterType(p), p, m.parameterCount()))
                next << (QVariantList(l) << v);
        lists = next;
    }
    return lists;
}

static QString call(RavelConfig& cfg, QMetaMethod const& m, QVariantList args)
{
    QGenericArgument a[4];
    for (int i = 0; i < args.size(); ++i) {
        if (args[i].typeId() != m.parameterType(i))
            qFatal("wrong argument type for %s", m.methodSignature().constData());
        a[i] = QGenericArgument(m.parameterMetaType(i).name(), args[i].constData());
    }
    if (m.returnType() == QMetaType::Void) {
        if (!m.invoke(&cfg, Qt::DirectConnection, a[0], a[1], a[2], a[3]))
            qFatal("cannot call %s", m.methodSignature().constData());
        return "void";
    }
    QVariant ret(m.returnMetaType());
    if (!m.invoke(&cfg, Qt::DirectConnection, QGenericReturnArgument(m.returnMetaType().name(), ret.data()), a[0], a[1], a[2], a[3]))
        qFatal("cannot call %s", m.methodSignature().constData());
    return show(ret);
}

static QList<QMetaMethod> invokables(RavelConfig const& cfg)
{
    QList<QMetaMethod> out;
    QMetaObject const* mo = cfg.metaObject();
    for (int i = mo->methodOffset(); i < mo->methodCount(); ++i)
        if (mo->method(i).methodType() == QMetaMethod::Method && !isSkipped(mo->method(i).name()))
            out << mo->method(i);
    return out;
}

// Every file: load it, make one change that takes to each setting, saving each time, then reset page by page.
static void oneChangeEach(QString const& name, std::function<void(Rig&)> const& prepare)
{
    Rig rig(name);
    prepare(rig);
    rig.load();
    rig.properties("as loaded");
    for (QMetaMethod const& m : invokables(*rig.cfg)) {
        if (!m.name().startsWith("set") && !m.name().startsWith("add") && !m.name().startsWith("cycle") && !m.name().startsWith("step"))
            continue;
        int tried = 0;
        for (QVariantList const& args : argumentLists(m, false)) {
            ++tried;
            call(*rig.cfg, m, args);
            if (!rig.signalNames.isEmpty()) {
                rig.save(QString::fromLatin1(m.name()) + show(QVariant(args)) + " at try " + QString::number(tried));
                break;
            }
        }
    }
    rig.properties("after one change each");
    rig.save("one change each", true);
    for (char const* c : { "page:general", "page:tabs", "page:media", "page:shortcuts", "page:privacy", "appearance", "tabs", "search", "lifecycle", "media", "fallback", "palette",
             "shortcuts", "scrolling", "boosts", "vim", "reader", "actions", "passwords", "credentials", "privacy", "automation", "nonsense" }) {
        rig.cfg->resetCategory(c);
        rig.save(QString("reset ") + c);
    }
    rig.properties("after the resets");
    rig.save("the resets", true);
    rig.cfg->loadFromPaths(rig.config, rig.theme, false);
    rig.properties("loaded again");
}

// A few files: call every invokable function with every value.
static void everyValue(QString const& name, QByteArray const& content, bool saving)
{
    QList<QMetaMethod> const methods = invokables(RavelConfig(false));
    for (QMetaMethod const& m : methods) {
        Rig rig(name + (saving ? " saving " : " not saving ") + QString::fromLatin1(m.methodSignature()));
        rig.put("config.toml", content);
        rig.cfg->loadFromPaths(rig.config, rig.theme, false);
        rig.cfg->setPersistenceEnabled(saving);
        rig.signalsSince();
        int n = 0;
        for (QVariantList const& args : argumentLists(m, true)) {
            QString const got = call(*rig.cfg, m, args);
            say(QString::number(n) + ' ' + show(QVariant(args)) + " -> " + got + ' ' + rig.signalsSince());
            if (++n % 500 == 0)
                rig.save("call " + QString::number(n));
        }
        rig.save("the last call", true);
        rig.properties("at the end");
    }
}

static void staticFunctions()
{
    say("\n##### static functions");
    say("sections " + RavelConfig::knownConfigSections().join('|') + " folders " + RavelConfig::defaultAutomationUploadFolders().join('|') + " icons " + RavelConfig::appIconVariants().join('|'));
    for (char const* set : { "", "/x/y" }) {
        qputenv("XDG_CONFIG_HOME", set);
        qputenv("XDG_STATE_HOME", set);
        say("paths " + RavelConfig::defaultConfigPath() + ' ' + RavelConfig::defaultThemePath() + ' ' + RavelConfig::defaultMigrationStatePath());
    }
    QStringList const all = g_words + kAddresses;
    using Norm = QString (*)(QString const&, bool*);
    QList<Norm> const norms { &RavelConfig::normalizeFallbackDomainPattern, &RavelConfig::extractFallbackDomainFromUserInput, &RavelConfig::normalizeSpaceAutomationKey, &RavelConfig::normalizeAutomationDomainPattern,
        &RavelConfig::extractAutomationDomainFromUserInput, &RavelConfig::normalizeAutomationUploadFolderPattern, &RavelConfig::normalizeBoostDomain, &RavelConfig::extractBoostDomainFromUserInput,
        &RavelConfig::normalizePrivacySitePattern, &RavelConfig::extractPrivacySiteFromUserInput, &RavelConfig::normalizePeekSiteKey, &RavelConfig::normalizeVimHintChars };
    using Check = bool (*)(QString const&);
    QList<Check> const checks { &RavelConfig::isValidPeekLinkTarget, &RavelConfig::isLikelyAuthOrOAuthUrl, &RavelConfig::isValidAutomationTrust, &RavelConfig::isValidLoginsMode, &RavelConfig::isAutomationSpaceKey,
        &RavelConfig::isValidWebMode, &RavelConfig::isValidSearchEngine, &RavelConfig::isValidAppIcon, &RavelConfig::isValidMotionMode, &RavelConfig::isValidMotionBounce, &RavelConfig::isValidMediaPlayingElsewhere,
        &RavelConfig::isValidMediaPausedElsewhere, &RavelConfig::isValidMediaLeftPaused, &RavelConfig::isValidMediaKeepPaused, &RavelConfig::isValidPaletteProvider, &RavelConfig::isExternalPaletteProvider,
        &RavelConfig::isValidCredentialsProvider, &RavelConfig::isValidSleepLevel, &RavelConfig::isValidSleepDuration, &RavelConfig::isValidMemoryBudget };
    for (QString const& w : all) {
        QString line = '"' + w + "\":";
        for (Norm f : norms) {
            bool ok = false;
            QString const r = f(w, &ok);
            line += QString::number(ok) + r + ';';
        }
        for (Check f : checks)
            line += QString::number(f(w));
        QString e1, e2, e3, e4;
        RavelConfig::TypedText const t = RavelConfig::judgeTypedText(w);
        line += RavelConfig::slugifySpaceName(w) + ';' + RavelConfig::siteHostForPrivacyUrl(w) + ';' + RavelConfig::registrableDomainForUrl(w) + ';' + QString::number(RavelConfig::isValidSearchCustomUrl(w, &e1)) + e1 + ';'
            + RavelConfig::normalizeNewTabUrl(w, &e2) + e2 + ';' + RavelConfig::searchEngineDisplayNameFor(w) + ';' + RavelConfig::searchTemplateForEngine(w, "https://a.com/%s") + ';'
            + RavelConfig::searchTemplateForEngine("custom", w) + ';' + RavelConfig::searchUrlForQuery(w, "https://a.com/?%s&x") + ';' + RavelConfig::searchActionLabelFor("kagi", {}, w, 12) + ';'
            + RavelConfig::normalizeSearchQuery(w, 9) + ';' + RavelConfig::extractNavigableWebUrl(w) + ';' + RavelConfig::formatOpenAddressLabel(w, 20) + ';' + (t.url.isEmpty() || t.kind == RavelConfig::TypedTextKind::InternalAddress ? QString() : RavelConfig::goToAddressLabel(t.url, 24, &e3, &e4)) + ';' + e3 + ';' + e4 + ';'
            + RavelConfig::resolveAddressInput(w, "https://a.com/?%s") + ';' + RavelConfig::displayHostForUrl(w) + ';' + show(RavelConfig::urlDisplayParts(w)) + ';'
            + QString::number(RavelConfig::parseMemoryBudgetMib(w).value_or(7));
        say(line + ';' + QString::number(int(t.kind)) + t.url);
    }
    for (QString const& a : kAddresses)
        for (QString const& b : kAddresses)
            say(a + " + " + b + ": " + QString::number(RavelConfig::isCrossSiteWebNavigation(a, b)) + RavelConfig::unwrapCrossSiteRedirectWrapper(a, b) + ' ' + QString::number(RavelConfig::hostMatchesAutomationPattern(a, b)));
    for (quint64 b : { 0ull, 1ull, 1ull << 20, 3ull << 29, 1ull << 30, 1ull << 33, 1ull << 34, 1ull << 35, 1ull << 40 })
        say(QString::number(RavelConfig::autoMemoryBudgetBytes(b)) + ' ' + RavelConfig::formatMemoryBudgetLabel(b));
}

static void wait(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
}

// Files that can't be written, files that change or break while Ravel runs, saving by timer, the desktop's own state.
static void situations(QByteArray const& every)
{
    auto edit = [](Rig& rig) {
        rig.cfg->setDensity("compact");
        rig.cfg->setAutomationEnabled(!rig.cfg->automationEnabled());
        rig.save("edits", true);
        rig.properties("after edits");
        say("open file " + QString::number(rig.cfg->openConfigFile()) + " folder " + QString::number(rig.cfg->openConfigFolder()) + ' ' + rig.cfg->lastDesktopOpenTargetForTesting() + ' ' + hash(bytes(rig.config)));
        say("snippet " + rig.cfg->pendingTomlSnippet());
    };
    { Rig r("no file"); r.load(); edit(r); }
    { Rig r("no folder"); r.config = r.dir + "/a/b/config.toml"; r.load(); edit(r); struct stat st {}; ::stat(QFile::encodeName(r.dir + "/a/b").constData(), &st); say("folder mode " + QString::number(st.st_mode, 8)); }
    { Rig r("no folder, opened first"); r.config = r.dir + "/a/b/config.toml"; r.load(); say("open " + QString::number(r.cfg->openConfigFile())); r.save("open", true); }
    { Rig r("read-only file"); r.put("config.toml", every); ::chmod(QFile::encodeName(r.config).constData(), 0444); r.load(); edit(r); }
    { Rig r("read-only folder"); ::chmod(QFile::encodeName(r.dir).constData(), 0555); r.load(); edit(r); ::chmod(QFile::encodeName(r.dir).constData(), 0755); }
    { Rig r("link to a file"); r.put("real/c.toml", every); QFile::link(r.dir + "/real/c.toml", r.config); r.load(); edit(r); say("still a link " + QString::number(QFileInfo(r.config).isSymLink())); }
    { Rig r("link to nothing"); QFile::link(r.dir + "/gone.toml", r.config); r.load(); edit(r); }
    { Rig r("link to a read-only file"); r.put("real/c.toml", every); ::chmod(QFile::encodeName(r.dir + "/real").constData(), 0555); QFile::link(r.dir + "/real/c.toml", r.config); r.load(); edit(r); ::chmod(QFile::encodeName(r.dir + "/real").constData(), 0755); }
    { Rig r("a folder instead of a file"); QDir().mkpath(r.config); r.load(); edit(r); }
    { Rig r("a pipe instead of a file"); ::mkfifo(QFile::encodeName(r.config).constData(), 0600); r.load(); edit(r); }
    { Rig r("too large"); r.put("config.toml", QByteArray(1024 * 1024 + 1, '#')); r.load(); edit(r); }
    { Rig r("private file keeps its mode"); r.put("config.toml", every); ::chmod(QFile::encodeName(r.config).constData(), 0640); r.load(); edit(r); }
    { Rig r("broken on disk before saving"); r.put("config.toml", every); r.load(); r.cfg->setDensity("compact"); r.put("config.toml", "[oops"); r.save("broken", true); }
    { Rig r("invalid on disk before saving"); r.put("config.toml", every); r.load(); r.cfg->setDensity("compact"); r.put("config.toml", "[sidebar]\nwidth = 1\n"); r.save("invalid", true); }
    for (char const* theme : { "[colors]\naccent = \"#010203\"\nmode = \"light\"\n", "include = \"more/a.toml\"\n[colors]\ndanger = \"red\"\n", "[colors]\naccent = 3\n", "[colors\n", "include = \"theme.toml\"\n" }) {
        Rig r(QString("theme file ") + theme);
        r.put("theme.toml", theme);
        r.put("more/a.toml", "include = \"b.toml\"\n[font]\nfamily = \"Mono\"\n");
        r.put("more/b.toml", "[theme]\ninclude = \"../theme.toml\"\nglass = \"#111111\"\nglass_opacity = 0.4\nworkspace_tint = 0.2\nelevated=\"#222222\"\npopover=\"#333333\"\naccent_text=\"#444444\"\n");
        r.load();
        r.properties("with a theme");
        r.put("config.toml", "[theme]\ninclude = \"more/a.toml\"\n");
        r.cfg->reload();
        r.properties("with an include in config.toml");
        edit(r);
    }
    {
        Rig r("theme includes nested too deep");
        for (int i = 0; i < 8; ++i)
            r.put(QString("t%1.toml").arg(i), QString("include = \"t%1.toml\"\n[colors]\n%2 = \"#0%1000%1\"\n").arg(i + 1).arg(QStringList { "glass", "elevated", "popover", "accent", "accent_text", "danger", "glass", "accent" }[i]).toUtf8());
        r.put("config.toml", "[theme]\ninclude = \"t0.toml\"\n");
        r.load();
        r.properties("nested");
    }
    {
        Rig r("changes on disk while running, and saving by timer");
        r.put("config.toml", every);
        r.load(true);
        auto step = [&](char const* what) { wait(700); say(QString(what) + ": " + r.cfg->saveState() + ' ' + r.signalsSince() + ' ' + hash(bytes(r.config))); };
        r.cfg->setDensity("comfortable");
        step("saved by timer");
        wait(1700);
        step("back to idle");
        r.put("config.toml", "[automation]\nenabled = true\n");
        step("changed on disk");
        r.properties("changed on disk");
        r.put("config.toml", "[automation\n");
        step("broken on disk");
        r.cfg->setAutomationEnabled(true);
        r.cfg->setDensity("compact");
        r.properties("broken on disk");
        r.put("config.toml", "[automation]\nenabled = true\nnew_key = 1\n[later]\na = 1\n");
        step("mended on disk, with keys from a newer Ravel");
        r.put("theme.toml", "[colors]\naccent = 5\n");
        step("broken theme");
        r.properties("broken theme");
        r.put("theme.toml", "[colors]\naccent = \"#abcdef\"\n");
        step("mended theme");
        QFile::remove(r.config);
        step("removed");
        r.properties("removed");
    }
    {
        Rig r("what the desktop says");
        for (QByteArray const& c : { QByteArray(), QByteArray("[theme]\nmode = \"light\"\n[palette]\nprovider = \"auto\"\n[motion]\nmode = \"off\"\n") }) {
            r.put("config.toml", c);
            r.load();
            for (std::optional<bool> dark : { std::optional<bool>(true), std::optional<bool>(false), std::optional<bool>() })
                for (QColor accent : { QColor("#123456"), QColor() }) {
                    r.cfg->setOsThemeState(dark, accent);
                    r.cfg->setOsAnimationsEnabled(dark);
                    r.cfg->setTopDetectedPaletteLauncher(accent.isValid() ? "walker" : "nonsense");
                    r.cfg->setPlatformCapabilitiesForTesting(accent.isValid(), false, dark.value_or(false));
                    r.cfg->setStartupAlphaBuffer(accent.isValid());
                    r.cfg->setSidebarWidth(accent.isValid() ? 100 : 400);
                    r.cfg->setSidebarCollapsed(accent.isValid());
                    say(r.signalsSince());
                    r.properties("desktop");
                }
            r.cfg->refreshPlatformCapabilities();
            r.properties("this desktop");
        }
    }
    for (QByteArray const& state : { QByteArray("<none>"), QByteArray("{}"), QByteArray("{\"automation_space_logins_off_v1\":true,\"x\":1}"), QByteArray("{\"x\":1}"), QByteArray("nonsense") }) {
        Rig r("old Automation logins, state " + QString::fromLatin1(state));
        r.put("config.toml", "[automation.spaces.automation]\nallow_agent_auth = true\n[automation.spaces.work]\nallow_agent_auth = true\n");
        if (state != "<none>")
            r.put("state/m.json", state);
        r.load();
        for (int i = 0; i < 2; ++i)
            say("moved " + QString::number(r.cfg->migrateAutomationSpaceLoginsOffOnce(r.dir + "/state/m.json")) + ' ' + QString::fromUtf8(bytes(r.dir + "/state/m.json")));
        r.save("the move", true);
        say("Space moved " + QString::number(r.cfg->migrateSpaceAutomationPolicy("work", "abc-1")));
        r.save("a Space's rules moved", true);
        say("removed " + QString::number(r.cfg->removeSpaceAutomationPolicy("abc-1")));
        r.save("a Space's rules removed", true);
    }
}

// The comparison means little if the "every setting" sample is refused or leaves something at its default.
static void checkEverySetting(QByteArray const& every)
{
    // Not settings of their own, or the same whatever the file says.
    QStringList const same { "osAccent", "elevatedColor", "popoverColor", "hasCustomPopoverColor", "appIconVariants", "searchCustomUrlValid", "searchCustomUrlError", "searchEnginePresets", "newTabUrlValid", "newTabUrlError",
        "lifecycleAutoMemoryBudgetLabel", "tilingDesktop", "desktopReducesMotion", "configFilePath", "configFileDisplayPath", "configDirDisplayPath", "saveState", "saveStateMessage", "readOnlyConfig", "configEditable", "lastConfigError",
        "configWarnings", "lastThemeError", "themeFilePath", "themeFileValues", "glassRestartRequired", "lifecycleExemptPinnedMigrated", "builtinPaletteActive",
        "automationSpaceEffectiveEnabled", "automationRevision" };
    RavelConfig plain(false), full(false);
    for (RavelConfig* c : { &plain, &full })
        c->setPlatformCapabilitiesForTesting(true, false, false);
    plain.loadFromTomlStrings({});
    if (!full.loadFromTomlStrings(QString::fromUtf8(every)) || !full.configWarnings().isEmpty())
        qFatal("every-setting.toml: %s %s", qPrintable(full.lastConfigError()), qPrintable(full.configWarnings().join(' ')));
    QStringList left;
    for (int i = plain.metaObject()->propertyOffset(); i < plain.metaObject()->propertyCount(); ++i) {
        QMetaProperty const p = plain.metaObject()->property(i);
        if (!same.contains(p.name()) && show(p.read(&plain)) == show(p.read(&full)))
            left << p.name();
    }
    if (!left.isEmpty())
        qFatal("every-setting.toml leaves these at their default: %s", qPrintable(left.join(' ')));
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName("settings-probe");
    if (argc != 6)
        return 2;
    std::ios::sync_with_stdio(false);
    std::cerr.rdbuf(std::cout.rdbuf()); // warnings in their place between the other lines
    g_words = QString::fromUtf8(bytes(argv[1])).split('\n', Qt::SkipEmptyParts);
    g_work = QString::fromLocal8Bit(argv[4]) + "/work";
    QString const samples = QString::fromLocal8Bit(argv[2]);
    QByteArray const every = bytes(samples + "/every-setting.toml"), old = bytes(samples + "/old-format.toml");
    checkEverySetting(every);
    QByteArray const part = argv[5];
    if (part == "files") {
        for (QString const& folder : { samples, QString::fromLocal8Bit(argv[3]), argv[3] + QString("/peek"), argv[3] + QString("/media") })
            for (QFileInfo const& f : QDir(folder).entryInfoList({ "*.toml" }, QDir::Files, QDir::Name)) {
                QByteArray const content = bytes(f.absoluteFilePath());
                oneChangeEach(f.fileName(), [&](Rig& rig) {
                    rig.put("config.toml", content);
                    RavelConfig::PrivacySettings const p = RavelConfig::loadPrivacySettingsFromFile(rig.config);
                    say("privacy only " + QString::number(p.blockAdsAndTrackers) + QString::number(p.hideCookiePopups) + QString::number(p.updateListsDaily) + p.allowedSites.join('|'));
                    say("from a string " + QString::number(rig.cfg->loadFromTomlStrings(QString::fromUtf8(content), QString::fromUtf8(content))) + ' ' + rig.cfg->lastConfigError() + ' ' + rig.cfg->lastThemeError() + ' ' + rig.signalsSince());
                });
            }
    } else if (part == "values") {
        for (bool saving : { true, false }) {
            everyValue("empty file", "", saving);
            everyValue("every setting", every, saving);
        }
        everyValue("old format", old, true);
    } else {
        staticFunctions();
        situations(every);
    }
    return 0;
}
