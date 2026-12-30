// RAV-194: a brand-new Linux account has a home folder and nothing in it: no ~/.config, no ~/.local,
// no ~/.cache. Everything Ravel saves must work there, in folders only this user can open, and with
// XDG_*_HOME variables that name folders nobody has made yet. A config that really is read-only
// (Home Manager, a link into /nix/store) must be left exactly as it is.

#include "boosts/BoostsManager.h"
#include "config/OnboardingManager.h"
#include "config/PrivateFolders.h"
#include "config/RavelConfig.h"
#include "engine/ContentBlockerBridge.h"
#include "engine/CrashLogStore.h"
#include "media/PipGeometryStore.h"
#include "model/HistoryStore.h"
#include "model/PeekGeometryStore.h"
#include "model/SessionStore.h"
#include "model/SitePrefsStore.h"
#include "rules/RuleApprovals.h"
#include "rules/RulesFile.h"

#include <QCoreApplication>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonObject>
#include <QTemporaryDir>

#include <cstdlib>
#include <functional>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

using namespace Ravel;
using Ravel::Rules::Rule;
using Ravel::Rules::RuleApprovals;

namespace {

int g_failures = 0;

void expect(bool ok, QString const& what)
{
    std::cout << (ok ? "PASS: " : "FAIL: ") << what.toStdString() << '\n';
    if (!ok)
        ++g_failures;
}

mode_t modeOf(QString const& path)
{
    struct stat st {};
    return ::lstat(QFile::encodeName(path).constData(), &st) == 0 ? (st.st_mode & 07777) : 0;
}

QByteArray contentsOf(QString const& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

void write(QString const& path, QByteArray const& bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size())
        expect(false, QStringLiteral("test setup: write %1").arg(path));
}

// Points this process at a home folder. With `xdg`, the XDG variables name folders two levels deep
// that don't exist; without, they are unset and the usual places under the home folder count.
void useHome(QString const& home, bool xdg)
{
    qputenv("HOME", QFile::encodeName(home));
    for (char const* name : { "CONFIG", "DATA", "STATE", "CACHE" }) {
        QByteArray const variable = QByteArray("XDG_") + name + "_HOME";
        if (xdg)
            qputenv(variable.constData(), QFile::encodeName(home + QStringLiteral("/not/made/yet/") + QString::fromLatin1(name).toLower()));
        else
            qunsetenv(variable.constData());
    }
    // These checks save to the default places, so those must be inside the temporary home.
    for (QString const& path : { RavelConfig::defaultConfigPath(), SessionStore::defaultSessionPath(), CrashLogStore::defaultLogPath() }) {
        if (!home.startsWith(QDir::tempPath() + QLatin1Char('/')) || !path.startsWith(home + QLatin1Char('/'))) {
            std::cerr << "stopping: " << path.toStdString() << " is not in the temporary home\n";
            std::exit(2);
        }
    }
}

void testEverythingSaves(bool xdg)
{
    QTemporaryDir tmp;
    QString const home = tmp.filePath(QStringLiteral("home"));
    QDir().mkdir(home);
    ::chmod(QFile::encodeName(home).constData(), 0755);
    useHome(home, xdg);
    QString const on = xdg ? QStringLiteral(" [XDG folders missing]") : QStringLiteral(" [empty home]");

    // The welcome: pick a search engine, close, open again.
    {
        RavelConfig cfg(false);
        cfg.loadFromPaths(RavelConfig::defaultConfigPath(), RavelConfig::defaultThemePath(), false);
        cfg.setPersistenceEnabled(true);
        expect(!cfg.readOnlyConfig(), QStringLiteral("the config is not called read-only") + on);
        cfg.setSearchEngine(QStringLiteral("startpage"));
        cfg.flushPendingWrites();
        expect(cfg.saveState() == QStringLiteral("saved"),
            QStringLiteral("the search engine choice is saved (state: %1)").arg(cfg.saveState()) + on);
    }
    {
        RavelConfig again(false);
        again.loadFromPaths(RavelConfig::defaultConfigPath(), RavelConfig::defaultThemePath(), false);
        expect(again.searchEngine() == QStringLiteral("startpage"),
            QStringLiteral("after a restart the search engine is still the one picked (%1)").arg(again.searchEngine()) + on);
    }
    expect(modeOf(RavelConfig::defaultConfigPath()) == 0600, QStringLiteral("config.toml is private") + on);

    OnboardingManager onboarding(nullptr);
    expect(onboarding.complete() && QFileInfo::exists(OnboardingManager::defaultStatePath()),
        QStringLiteral("finishing the welcome is remembered") + on);

    expect(BoostsManager::instance() != nullptr && makePrivateFolder(BoostsManager::defaultBoostsDir()),
        QStringLiteral("the boosts folder can be made") + on);

    QString err;
    expect(SessionStore::saveJsonToFile(SessionStore::defaultSessionPath(), QJsonObject { { QStringLiteral("version"), 1 } }, &err),
        QStringLiteral("open tabs are saved %1").arg(err) + on);

    HistoryStore history(true);
    history.setPersistenceEnabled(true);
    history.recordVisit(QStringLiteral("https://example.com/"), QStringLiteral("Example"));
    expect(history.saveNow() && QFileInfo::exists(HistoryStore::defaultHistoryPath()), QStringLiteral("history is saved") + on);

    SitePrefsStore prefs;
    prefs.setPersistenceEnabled(true);
    prefs.setZoomForUrl(QStringLiteral("https://example.com/"), 1.5);
    expect(prefs.saveNow() && QFileInfo::exists(SitePrefsStore::defaultPrefsPath()), QStringLiteral("page zoom is saved") + on);

    PipGeometryStore pip;
    pip.setPersistenceEnabled(true);
    pip.recordGeometry(10, 10, 500, 300, true);
    expect(pip.saveNow() && QFileInfo::exists(PipGeometryStore::defaultGeometryPath()), QStringLiteral("the video window size is saved") + on);

    PeekGeometryStore peek;
    peek.setPersistenceEnabled(true);
    peek.recordSize(700, 500);
    expect(peek.saveNow() && QFileInfo::exists(PeekGeometryStore::defaultGeometryPath()), QStringLiteral("the Mini Ravel size is saved") + on);

    Rule rule;
    rule.run = { QStringLiteral("true") };
    rule.on = QStringLiteral("load");
    RuleApprovals approvals;
    approvals.approve(rule, QDateTime::currentDateTimeUtc());
    expect(approvals.save() && QFileInfo::exists(RuleApprovals::defaultPath()), QStringLiteral("a rule approval is saved") + on);

    CrashLogStore crashes(true);
    crashes.setLogPathForTesting(CrashLogStore::defaultLogPath());
    crashes.setPersistenceEnabled(true);
    crashes.recordCrash(QStringLiteral("test"), QStringLiteral("https://example.com/"), {}, false);
    crashes.flush();
    expect(crashes.lastWriteSucceeded() && QFileInfo::exists(CrashLogStore::defaultLogPath()), QStringLiteral("the crash log is saved") + on);

    QString const lists = ContentBlockerBridge::resolveBundledListsDir();
    if (lists.isEmpty()) {
        std::cout << "SKIP: ad blocking lists (set RAVEL_CONTENT_BLOCKER_LISTS_DIR)\n";
    } else {
        QString const target = SitePrefsStore::defaultLadybirdProfilePath() + QStringLiteral("/content-blocking");
        expect(ContentBlockerBridge::seedBundledLists(target, true) && !QDir(target).isEmpty(),
            QStringLiteral("the ad blocking lists are put in place") + on);
    }

    // Every folder that wasn't there before is open to this user only; the home folder is untouched.
    int folders = 0;
    QDirIterator it(home, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        QString const folder = it.next();
        ++folders;
        if (modeOf(folder) != 0700)
            expect(false, QStringLiteral("%1 has mode %2, not 700").arg(folder.mid(home.size())).arg(modeOf(folder), 0, 8) + on);
    }
    expect(folders >= 5, QStringLiteral("%1 new folders checked for mode 700").arg(folders) + on);
    expect(modeOf(home) == 0755, QStringLiteral("the home folder keeps its permissions") + on);
}

void testBaseFoldersAreMadeAtStart()
{
    QTemporaryDir tmp;
    for (bool const xdg : { false, true }) {
        useHome(tmp.path(), xdg);
        makeMissingBaseFolders();
    }
    bool ok = true;
    for (char const* folder : { ".config", ".local/share", ".local/state", ".cache", "not/made/yet/config",
             "not/made/yet/data", "not/made/yet/state", "not/made/yet/cache" })
        ok = ok && modeOf(tmp.filePath(QString::fromLatin1(folder))) == 0700;
    expect(ok, QStringLiteral("the config, data, state and cache folders are made at start, private"));
}

void testExistingFoldersKeepTheirPermissions()
{
    QTemporaryDir tmp;
    QString const shared = tmp.filePath(QStringLiteral(".config"));
    QDir().mkdir(shared);
    ::chmod(QFile::encodeName(shared).constData(), 0755);
    expect(makePrivateFolder(shared + QStringLiteral("/a/b")) && modeOf(shared) == 0755
            && modeOf(shared + QStringLiteral("/a")) == 0700 && modeOf(shared + QStringLiteral("/a/b")) == 0700,
        QStringLiteral("a folder that already exists keeps its permissions; new ones below it are private"));
    expect(makePrivateFolder(shared + QStringLiteral("/a/b")), QStringLiteral("making a folder twice is fine"));

    write(shared + QStringLiteral("/file"), "x");
    expect(!makePrivateFolder(shared + QStringLiteral("/file/sub")) && contentsOf(shared + QStringLiteral("/file")) == "x",
        QStringLiteral("a file in the way is reported, not replaced"));
}

void waitFor(std::function<bool()> const& done, int ms)
{
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents, 20);
}

// RAV-217: a Boost file made by hand is noticed while Ravel runs, though ~/.config/ravel wasn't there
// when it started.
void testHandMadeBoostIsNoticed()
{
    auto* boosts = BoostsManager::instance();
    auto const found = [&] { return boosts->discoveredDomains().size() == 1; };
    for (bool const configExists : { true, false }) {
        for (bool const slowly : { false, true }) {
            QTemporaryDir tmp;
            useHome(tmp.path(), false);
            QString const config = tmp.filePath(QStringLiteral(".config"));
            if (configExists)
                QDir().mkdir(config);
            QString const on = QStringLiteral(" [%1, %2]").arg(configExists ? QStringLiteral("no ~/.config/ravel") : QStringLiteral("no ~/.config"),
                slowly ? QStringLiteral("made step by step") : QStringLiteral("made at once"));
            boosts->setBoostsDirForTesting(BoostsManager::defaultBoostsDir(), /*watchDir=*/true);

            // Other programs using ~/.config are none of our business.
            int reloads = 0;
            auto const counter = QObject::connect(boosts, &BoostsManager::boostsChanged, boosts, [&] { ++reloads; });
            if (configExists) {
                QDir().mkdir(config + QStringLiteral("/other-program"));
                write(config + QStringLiteral("/other.conf"), "x");
                waitFor([&] { return reloads > 0; }, 500);
                expect(reloads == 0, QStringLiteral("another program's files in ~/.config don't reload the boosts") + on);
            }

            QStringList const folders { config, config + QStringLiteral("/ravel"), config + QStringLiteral("/ravel/boosts") };
            for (QString const& folder : folders) {
                QDir().mkdir(folder);
                if (slowly)
                    waitFor([] { return false; }, 300);
            }
            write(folders.last() + QStringLiteral("/example.com.css"), "body { color: red }");
            waitFor(found, 5000);
            expect(found(), QStringLiteral("a boost made by hand is noticed without a restart") + on);

            QDir(folders.last()).removeRecursively();
            waitFor([&] { return !found(); }, 5000);
            expect(!found(), QStringLiteral("and so is removing it") + on);
            QObject::disconnect(counter);
        }
    }

    // Only the parent changes. Moving the folder back restores the boost, but
    // linking to the same files must never load them through a symlink.
    {
        QTemporaryDir tmp;
        useHome(tmp.path(), false);
        QString const folder = BoostsManager::defaultBoostsDir();
        QString const elsewhere = tmp.filePath(QStringLiteral("dotfiles"));
        QDir().mkpath(folder);
        write(folder + QStringLiteral("/example.com.css"), "body { color: red }");
        boosts->setBoostsDirForTesting(folder, /*watchDir=*/true);
        expect(found() && QDir().rename(folder, elsewhere), QStringLiteral("moved the active boosts folder away"));
        waitFor([&] { return boosts->discoveredDomains().isEmpty(); }, 5000);
        expect(boosts->discoveredDomains().isEmpty(), QStringLiteral("moving the boosts folder away turns its boosts off"));

        int const revision = boosts->scriptRevision();
        expect(QFile::link(elsewhere, folder), QStringLiteral("linked the boosts folder to the moved files"));
        waitFor([&] { return boosts->scriptRevision() != revision; }, 5000);
        expect(boosts->scriptRevision() != revision && boosts->discoveredDomains().isEmpty(),
            QStringLiteral("reloading a linked boosts folder keeps its boosts off"));
        expect(QFile::remove(folder) && QDir().rename(elsewhere, folder), QStringLiteral("replaced the link with the original folder"));
        waitFor(found, 5000);
        expect(found(), QStringLiteral("restoring the real folder turns boosts on again without a restart"));
    }
    boosts->setBoostsDirForTesting(QString(), /*watchDir=*/false);
}

struct Attempt {
    bool readOnly;
    QString state;
    QString message;
};

Attempt tryToSave()
{
    RavelConfig cfg(false);
    cfg.loadFromPaths(RavelConfig::defaultConfigPath(), RavelConfig::defaultThemePath(), false);
    cfg.setPersistenceEnabled(true);
    bool const readOnly = cfg.readOnlyConfig();
    cfg.setSearchEngine(QStringLiteral("startpage"));
    cfg.flushPendingWrites();
    expect(cfg.searchEngine() == QStringLiteral("startpage"), QStringLiteral("a read-only config: the choice still works until Ravel is closed"));
    return { readOnly && cfg.readOnlyConfig(), cfg.saveState(), cfg.saveStateMessage() };
}

void testReadOnlyConfigIsRespected()
{
    if (::geteuid() == 0) {
        std::cout << "SKIP: read-only checks (root can write anywhere)\n";
        return;
    }
    QByteArray const managed = "[search]\nengine = \"kagi\"\n";
    auto expectSessionOnly = [](Attempt const& a, QString const& what) {
        expect(a.readOnly && a.state == QStringLiteral("session-only"),
            QStringLiteral("%1: treated as read-only (%2: %3)").arg(what, a.state, a.message));
    };
    // A linked parent is rejected during the initial read, before checking whether the target is writable.
    auto expectBlocked = [](Attempt const& a, QString const& what) {
        expect(a.state == QStringLiteral("blocked") && !a.message.isEmpty(),
            QStringLiteral("%1: saving blocked (%2: %3)").arg(what, a.state, a.message));
    };

    // Home Manager: config.toml is a link to a read-only file in a read-only folder (the Nix store).
    {
        QTemporaryDir tmp;
        QString const store = tmp.filePath(QStringLiteral("store"));
        QString const dir = tmp.filePath(QStringLiteral(".config/ravel"));
        QDir().mkpath(dir);
        QDir().mkpath(store);
        write(store + QStringLiteral("/config.toml"), managed);
        ::chmod(QFile::encodeName(store + QStringLiteral("/config.toml")).constData(), 0444);
        ::chmod(QFile::encodeName(store).constData(), 0555);
        QFile::link(store + QStringLiteral("/config.toml"), dir + QStringLiteral("/config.toml"));
        useHome(tmp.path(), false);
        expectSessionOnly(tryToSave(), QStringLiteral("config.toml linked into a read-only store"));
        expect(QFileInfo(dir + QStringLiteral("/config.toml")).isSymLink() && contentsOf(store + QStringLiteral("/config.toml")) == managed,
            QStringLiteral("the link and the file it points to are unchanged"));
        ::chmod(QFile::encodeName(store).constData(), 0755);
    }

    // The whole ravel folder is a link to a read-only folder with no config.toml in it.
    {
        QTemporaryDir tmp;
        QString const store = tmp.filePath(QStringLiteral("store"));
        QDir().mkpath(store);
        QDir().mkpath(tmp.filePath(QStringLiteral(".config")));
        ::chmod(QFile::encodeName(store).constData(), 0555);
        QFile::link(store, tmp.filePath(QStringLiteral(".config/ravel")));
        useHome(tmp.path(), false);
        expectBlocked(tryToSave(), QStringLiteral("~/.config/ravel linked to a read-only folder"));
        expect(QFileInfo(tmp.filePath(QStringLiteral(".config/ravel"))).isSymLink() && QDir(store).isEmpty(),
            QStringLiteral("the linked folder is unchanged"));
        ::chmod(QFile::encodeName(store).constData(), 0755);
    }

    // A link whose target is gone (a cleaned-up store path) is somebody's setup too.
    {
        QTemporaryDir tmp;
        QDir().mkpath(tmp.filePath(QStringLiteral(".config")));
        QFile::link(tmp.filePath(QStringLiteral("gone/ravel")), tmp.filePath(QStringLiteral(".config/ravel")));
        useHome(tmp.path(), false);
        expectBlocked(tryToSave(), QStringLiteral("~/.config/ravel linked to a folder that is gone"));
        expect(QFileInfo(tmp.filePath(QStringLiteral(".config/ravel"))).isSymLink() && !QFileInfo::exists(tmp.filePath(QStringLiteral("gone"))),
            QStringLiteral("the broken link is unchanged and nothing is made at its target"));
    }

    // No ~/.config, in a home folder that can't be written to.
    {
        QTemporaryDir tmp;
        QString const home = tmp.filePath(QStringLiteral("home"));
        QDir().mkpath(home);
        ::chmod(QFile::encodeName(home).constData(), 0555);
        useHome(home, false);
        expectSessionOnly(tryToSave(), QStringLiteral("a home folder that can't be written to"));
        expect(QDir(home).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty(),
            QStringLiteral("nothing was made in it"));
        ::chmod(QFile::encodeName(home).constData(), 0755);
    }
}

}

int main(int argc, char** argv)
{
    // Never near a real profile, whatever the caller's environment: each check sets its own HOME.
    QTemporaryDir start;
    useHome(start.path(), false);
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("RAVEL_TEST_SANDBOX", "1");
    ::umask(022);
    QGuiApplication app(argc, argv);
    // RavelConfig never saves to the default place from a program named like a test, and that is the
    // very thing to check here. Its other guard stays on: RAVEL_TEST_SANDBOX allows only paths in the
    // temporary folder, and useHome() stops the test if a default path is anywhere else.
    app.setApplicationName(QStringLiteral("ravel-shell"));

    testEverythingSaves(false);
    testEverythingSaves(true);
    testBaseFoldersAreMadeAtStart();
    testExistingFoldersKeepTheirPermissions();
    testReadOnlyConfigIsRespected();
    testHandMadeBoostIsNoticed();

    std::cout << (g_failures ? "ravel-fresh-account-tests: FAILED\n" : "ravel-fresh-account-tests: all passed\n");
    return g_failures ? 1 : 0;
}
