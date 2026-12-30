#include "config/RavelConfig.h"
#include "config/TomlReader.h"
#include "media/PipGeometryStore.h"
#include "model/HistoryStore.h"
#include "model/PeekGeometryStore.h"
#include "model/SafeStateFile.h"
#include "model/SessionStore.h"
#include "model/SitePrefsStore.h"
#include "model/TabManager.h"

#include <QGuiApplication>
#include <QJsonArray>
#include <QTemporaryDir>
#include <iostream>

using namespace Ravel;

namespace {

int checks = 0;
int failures = 0;

void check(bool ok, char const* name)
{
    ++checks;
    if (!ok)
        ++failures;
    std::cout << (ok ? "PASS " : "FAIL ") << name << std::endl;
}

constexpr auto url = "https://example.test/article";

bool consistent(TabManager const& tabs, int expected)
{
    QSet<int> ids;
    for (int i = 0; i < tabs.rowCount(); ++i) {
        auto const* tab = tabs.tabAt(i);
        if (!tab || tab != tabs.tabById(tab->id) || ids.contains(tab->id))
            return false;
        ids.insert(tab->id);
    }
    return ids.size() == expected && tabs.tabs().size() == expected;
}

void growAndClose(TabManager& tabs, int id)
{
    auto const* before = tabs.tabById(id);
    for (int i = 0; i < 64; ++i)
        tabs.createTab(QStringLiteral("https://growth.test/"), false);
    check(before && tabs.tabById(id) == before, "growth keeps entry address");
    check(tabs.closeTab(id) && before && before->id == id, "closed entry lives until turn ends");
}

template<typename Operation>
void mutateDuring(TabManager& tabs, int target, int role, char const* name, Operation operation)
{
    int const rows = tabs.rowCount();
    bool fired = false;
    auto conn = QObject::connect(&tabs, &TabManager::dataChanged, &tabs,
        [&](QModelIndex const&, QModelIndex const&, QList<int> const& roles) {
            if (!fired && roles.contains(role)) {
                fired = true;
                growAndClose(tabs, target);
            }
        });
    operation();
    QObject::disconnect(conn);
    check(fired && !tabs.tabById(target) && consistent(tabs, rows + 63), name);
    QCoreApplication::processEvents();
}

void reentrancy()
{
    {
        RavelConfig config(false);
        config.setNewTabPage(QStringLiteral("website"));
        config.setNewTabUrl(QStringLiteral("https://start.test/"));
        TabManager tabs;
        tabs.setConfigForTesting(&config);
        int const survivor = tabs.createTab(url);
        tabs.beginDraft();
        int const draft = tabs.activeTabId();
        bool fired = false;
        tabs.setBeforeTabWakeCallback([&](int id) {
            if (id == draft && !fired) {
                fired = true;
                growAndClose(tabs, id);
            }
        });
        tabs.createTab(url);
        check(fired && !tabs.tabById(draft) && tabs.tabById(survivor) && consistent(tabs, 66),
            "draft removal rechecks row after wake callback");
    }
    for (bool mini : { false, true }) {
        TabManager tabs;
        int const a = tabs.createTab(url);
        int const b = tabs.createTab(url, false);
        tabs.setTabPinned(a, true);
        tabs.setTabPinned(b, true);
        if (mini) {
            check(tabs.hostTabInMiniRavel(b), "Mini Ravel setup");
        } else {
            int const peer = tabs.createTab(url, false);
            tabs.setTabPinned(peer, true);
            check(!tabs.splitTabs(a, peer).isEmpty(), "split setup");
        }
        mutateDuring(tabs, a, mini ? TabManager::StackIdRole : TabManager::SplitGroupIdRole,
            mini ? "stack from Mini Ravel" : "stack from split", [&] { tabs.stackTabs(a, b); });
        check(tabs.tabById(b) && tabs.tabById(b)->stackId.isEmpty(), "surviving tab has no stale stack");
    }
    {
        TabManager tabs;
        int const a = tabs.createTab(url);
        int const b = tabs.createTab(url, false);
        tabs.setTabPinned(b, true);
        check(!tabs.splitTabs(a, b).isEmpty(), "pinned split setup");
        mutateDuring(tabs, b, TabManager::IsPinnedRole, "return pinned tab from split", [&] { tabs.unsplitTab(b); });
    }
    {
        TabManager tabs;
        int const a = tabs.createTab(url);
        std::function<void(QString)> finish;
        tabs.setReaderExtractHookForTesting([&](int, auto cb) { finish = std::move(cb); });
        QString reason;
        QObject::connect(&tabs, &TabManager::readerUnavailable, [&](int, QString const& why) { reason = why; });
        check(tabs.enterReaderMode(a) && finish, "reader extraction started");
        mutateDuring(tabs, a, TabManager::ReaderStateRole, "reader extraction failure", [&] {
            if (finish)
                finish({});
        });
        check(reason == "timeout", "reader reason survives close");
    }
    {
        TabManager tabs;
        auto const folder = tabs.createGroup("Media", true);
        tabs.createTabInGroup(folder, url, false);
        int const stray = tabs.createTab(url, false);
        mutateDuring(tabs, stray, TabManager::GroupIdRole, "tidy Today into folder", [&] { tabs.tidyTodayTabs(); });
    }
    {
        TabManager tabs;
        int const a = tabs.createTab(url);
        TabManager::CloseHooksForTesting hooks;
        hooks.isLiveWebTab = hooks.needsBeforeUnloadCheck = [=](int id) { return id == a; };
        bool stale = false;
        hooks.requestClosePreflight = [&](int) { stale = true; };
        tabs.setCloseHooksForTesting(std::move(hooks));
        bool fired = false;
        tabs.setBeforeTabWakeCallback([&](int id) {
            if (id == a && !fired) {
                fired = true;
                growAndClose(tabs, id);
            }
        });
        tabs.prepareWindowClose();
        check(fired && !stale && consistent(tabs, 64), "quit preflight rechecks closed tab");
    }
    {
        TabManager tabs;
        int const a = tabs.createTab(url);
        bool fired = false;
        QObject::connect(&tabs, &TabManager::dataChanged, &tabs, [&] {
            if (!fired) {
                fired = true;
                tabs.closeTab(a);
            }
        });
        int const next = tabs.createTab(url, true, 1);
        check(fired && consistent(tabs, 1) && tabs.tabAt(0)->id == next, "insertion reclamps after shrink");
    }
}

void restore()
{
    TabManager tabs;
    QJsonObject root {
        { "version", 1 }, { "nextWorkspaceId", INT_MAX },
        { "tabs", QJsonArray { QJsonObject { { "id", INT_MAX }, { "url", url },
            { "title", QString(5 * 1024 * 1024, 'x') }, { "lastActiveMs", 1e100 } } } },
        { "groups", QJsonArray {
            QJsonObject { { "id", "group-1" }, { "parentGroupId", "group-2" } },
            QJsonObject { { "id", "group-2" }, { "parentGroupId", "group-1" } } } },
    };
    check(tabs.restoreSessionFromJson(root) && consistent(tabs, 1), "restore malformed session");
    auto const* tab = tabs.tabAt(0);
    check(tab && tab->id > 0 && tab->id <= 1'000'000'000 && tabs.createTab(url) > 0, "bounded restored IDs");
    check(tab && tab->title.size() == 512, "5 MiB title capped");
    check(tabs.groups().size() == 2 && tabs.groups()[0].parentGroupId.isEmpty()
            && tabs.groups()[1].parentGroupId.isEmpty(), "two-node folder cycle broken");
    check(!safeJsonTimestampMs(1e100) && !safeJsonTimestampMs(-1) && safeJsonTimestampMs(123) == 123, "timestamp bounds");
    check(!Toml::parse(QByteArray("x = ") + QByteArray(70, '[') + "0" + QByteArray(70, ']')).ok, "TOML depth cap");
}

void files()
{
    QTemporaryDir dir;
    if (!dir.isValid()) {
        check(false, "temporary directory");
        return;
    }
    for (auto const* name : { "session", "history", "site-prefs", "peek-geometry", "pip-geometry", "session-cookies" }) {
        auto const path = dir.filePath(QString::fromLatin1(name));
        check(::mkfifo(QFile::encodeName(path).constData(), 0600) == 0
                && SessionStore::inspectJsonFile(path).status == SessionStore::LoadStatus::Damaged
                && SessionStore::quarantineDamagedFile(path) && !QFileInfo::exists(path), name);
    }
    auto const path = dir.filePath("state.json");
    {
        QString const historyPath = dir.filePath("history.json");
        QJsonObject const entry { { "url", url }, { "visitCount", INT_MAX }, { "visitedAtMs", 1e100 } };
        HistoryStore history(true);
        history.setHistoryPathForTesting(historyPath);
        check(SessionStore::saveJsonToFile(historyPath, { { "version", 1 }, { "entries", QJsonArray { entry, entry } } })
                && history.load() && history.entries().size() == 1 && history.entries().first().visitCount == 1'000'000'000
                && history.entries().first().visitedAtMs == 0, "history counts saturate on merge and timestamps stay bounded");
        history.recordVisit(url, QString(600, 'a'), {}, {}, 100000);
        history.recordVisit(QString::fromLatin1(url) + QString(4096, 'a'), {}, {}, {}, 100000);
        check(history.entries().size() == 1 && history.entries().first().title.size() == 512
                && history.entries().first().visitCount == 1'000'000'000, "history caps runtime titles, URLs and counts");
    }
    QByteArray const newer = R"({"version":99,"sites":{}})";
    check(SessionStore::saveBytesToFile(path, newer), "atomic publish");
    struct stat st {};
    check(!::stat(QFile::encodeName(path).constData(), &st) && (st.st_mode & 0777) == 0600, "published mode is 0600");
    SitePrefsStore prefs;
    prefs.setPrefsPathForTesting(path);
    check(!prefs.load() && !prefs.saveNow() && SessionStore::inspectJsonFile(path).rawBytes == newer, "newer site rules preserved");
    PeekGeometryStore mini;
    PipGeometryStore pip;
    mini.setGeometryPathForTesting(path);
    pip.setGeometryPathForTesting(path);
    check(!mini.load() && !mini.saveNow() && !pip.load() && !pip.saveNow()
            && SessionStore::inspectJsonFile(path).rawBytes == newer, "window geometry downgrade protection");
    auto const link = dir.filePath("link");
    check(QFile::link(path, link) && !SafeStateFile::write(link, "bad") && SessionStore::quarantineDamagedFile(link)
            && !QFileInfo(link).isSymLink() && SessionStore::inspectJsonFile(path).rawBytes == newer, "quarantine leaves link target alone");
}

}

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    {
        QObject owner;
        StableList<int> values;
        values.insert(-1, 1);
        values.insert(99, 2);
        values.append(3);
        auto* first = values.ptrAt(0);
        auto* last = values.ptrAt(2);
        values.removeAt(-1, &owner);
        values.removeIf([](int v) { return v == 1; }, &owner);
        check(!values.ptrAt(-1) && !values.ptrAt(2) && values.size() == 2 && first && *first == 1
                && values.ptrAt(1) == last, "removeIf preserves removed and surviving objects");
        QCoreApplication::processEvents();
    }
    reentrancy();
    restore();
    files();
    std::cout << "ravel-tabmodel-reentrancy checks=" << checks << " failures=" << failures << std::endl;
    return failures ? 1 : 0;
}
