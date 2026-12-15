// RAV-56: known-bug repros (expected-fail) and a TabManager structure fuzzer.
//
// Every check in this file reproduces a bug that is logged but not fixed yet. The binary exits 0
// while each bug still reproduces (XFAIL). When a fix lands, its check starts passing (XPASS) and
// the binary fails on purpose: move that check into the real suite (test_tab_model.cpp etc.) as a
// normal assertion and delete it here.
//
//   ravel-known-bugs-tests            run the repros (XFAIL = still broken, XPASS = fixed)
//   ravel-known-bugs-tests --strict   treat XFAIL as failure too (shows what is still broken)
//   ravel-known-bugs-tests --fuzz N [--steps S] [--seed FIRST]
//                                     run N seeded random sidebar sessions and report the first
//                                     invariant break per kind (exploration only, not in CTest)

#include "config/RavelConfig.h"
#include "model/SessionStore.h"
#include "model/TabManager.h"

#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <QTemporaryDir>
#include <QVariantMap>

#include <cstdlib>
#include <cstring>
#include <functional>
#include <iostream>

namespace {

int xfailCount = 0;
int xpassCount = 0;
bool strictMode = false;
bool traceMode = false;

// `fixed` is true once the bug no longer reproduces.
void known_bug(bool fixed, char const* id, char const* what)
{
    if (fixed) {
        ++xpassCount;
        std::cerr << "XPASS: " << id << ": " << what
                  << " (bug looks fixed: move this check into the real suite)\n";
        return;
    }
    ++xfailCount;
    std::cout << "XFAIL: " << id << ": " << what << '\n';
}

// ---------------------------------------------------------------------------------------------
// Bug: the shell's hand-written TOML subset reads valid TOML differently from raveld's `toml`
// crate. The Home Manager module checks the generated file with `raveld --check-config`, so a
// file that passes that check can still be rejected or half-read by the shell.
// ---------------------------------------------------------------------------------------------

void bug_config_quoted_space_key_rejected()
{
    // `[automation.spaces."work"]` is the same table as `[automation.spaces.work]` in TOML.
    // raveld accepts it; the shell keeps the quotes in the key, fails the whole file and falls
    // back to safe defaults (every other setting in the file is dropped too).
    Ravel::RavelConfig cfg(false);
    bool const ok = cfg.loadFromTomlStrings(QStringLiteral(
        "[sidebar]\nwidth = 300\n\n"
        "[automation]\nenabled = true\n\n"
        "[automation.spaces.\"work\"]\ntrust = \"read-only\"\n"));
    known_bug(ok && cfg.spaceAutomationTrust(QStringLiteral("work")) == QStringLiteral("read-only"),
        "RAV56-CFG-1",
        "quoted table key [automation.spaces.\"work\"] fails the whole config.toml in the shell");
}

void bug_config_inline_table_ignored()
{
    // `pinned = { sleep = "unload" }` inside [lifecycle] is valid TOML and raveld applies it.
    // The shell reports "unknown key lifecycle.pinned" and ignores the sleep level.
    Ravel::RavelConfig cfg(false);
    bool const ok = cfg.loadFromTomlStrings(QStringLiteral(
        "[lifecycle]\nenabled = true\npinned = { sleep = \"unload\", unload_after = \"2h\" }\n"));
    known_bug(ok && cfg.lifecycleKindSleep(QStringLiteral("pinned")) == QStringLiteral("unload"),
        "RAV56-CFG-2",
        "inline table pinned = { sleep = \"unload\" } under [lifecycle] is ignored by the shell");
}

void bug_config_unicode_escape_mangled()
{
    // TOML basic strings support \uXXXX. The shell drops the backslash and keeps "u00e9".
    Ravel::RavelConfig cfg(false);
    bool const ok = cfg.loadFromTomlStrings(QStringLiteral("[theme]\nfont_family = \"Caf\\u00e9 Sans\"\n"));
    known_bug(ok && cfg.fontFamily() == QString::fromUtf8("Caf\xC3\xA9 Sans"),
        "RAV56-CFG-3",
        "\\u00e9 escape in a TOML string is read as the letters u00e9");
}

void bug_config_dotted_key_ignored()
{
    // `[lifecycle]` + `pinned.sleep = "unload"` (a dotted key) is valid TOML and raveld applies it.
    Ravel::RavelConfig cfg(false);
    bool const ok = cfg.loadFromTomlStrings(QStringLiteral("[lifecycle]\npinned.sleep = \"unload\"\n"));
    known_bug(ok && cfg.lifecycleKindSleep(QStringLiteral("pinned")) == QStringLiteral("unload"),
        "RAV56-CFG-4",
        "dotted key pinned.sleep under [lifecycle] is ignored by the shell");
}

// ---------------------------------------------------------------------------------------------
// Bug: agent-opened tabs are left out of session.json on purpose, and restore treats a session
// with an empty "tabs" array as invalid. So if the user's last own tab is closed while they look
// at an agent tab, the next start backs session.json up to .bak and starts fresh: every Space,
// folder and archived tab is gone from the sidebar.
// ---------------------------------------------------------------------------------------------

void bug_session_only_agent_tabs_loses_spaces()
{
    QTemporaryDir dir;
    Ravel::TabManager m;
    m.setAutoSaveEnabled(false);
    m.setSessionPathForTesting(dir.filePath(QStringLiteral("session.json")));
    int const own = m.createTab(QStringLiteral("https://example.com/"), true);
    QString const work = m.createWorkspace(QStringLiteral("Work"));
    m.switchWorkspace(QStringLiteral("default"));
    int const agent = m.createAgentTab(QStringLiteral("default"), QStringLiteral("https://docs.example/"));
    m.activateTab(agent); // the user looks at what the agent opened
    m.closeTab(own);
    bool const saved = m.saveSessionNow();

    Ravel::TabManager next;
    next.setAutoSaveEnabled(false);
    next.setSessionPathForTesting(dir.filePath(QStringLiteral("session.json")));
    bool const loaded = next.loadSession();
    bool const keptWork = loaded && next.workspaceById(work) != nullptr;
    known_bug(saved && keptWork, "RAV56-SES-1",
        "a session whose only open tabs are agent tabs is discarded on restart, losing every Space and folder");
}

// ---------------------------------------------------------------------------------------------
// Bug (found by --fuzz): Reopen Closed Tab puts the tab back in its old folder with its old
// Pinned/Today flag, even if that folder was moved between Pinned and Today in the meantime. The
// tab then says "Today" while its folder says "Pinned" (or the other way round).
// ---------------------------------------------------------------------------------------------

void bug_reopen_closed_tab_keeps_stale_pinned_flag()
{
    Ravel::TabManager m;
    m.setAutoSaveEnabled(false);
    m.createTab(QStringLiteral("https://start.example/"), true);
    QString const folder = m.createGroup(QStringLiteral("Reading"), /*isPinned=*/true);
    int const tab = m.createTabInGroup(folder, QStringLiteral("https://article.example/"), true);
    m.closeTab(tab);
    m.setGroupPinned(folder, false); // the folder moves to Today
    int const reopened = m.reopenLastClosedTab();
    auto const* t = m.tabById(reopened);
    auto const* g = m.groupById(folder);
    bool const consistent = t && g && (t->groupId != folder || t->isPinned == g->isPinned);
    known_bug(consistent, "RAV56-DND-1",
        "Ctrl+Shift+T restores a tab as Pinned into a folder that has since moved to Today");
}

// ---------------------------------------------------------------------------------------------
// Bug (found by --fuzz): after undoing "Move to Space", the active tab can belong to a Space
// other than the one on screen. Deleting that other Space then closes the active tab without
// picking a new one, leaving activeTabId pointing at a tab that no longer exists.
// ---------------------------------------------------------------------------------------------

void bug_delete_space_holding_active_tab_after_undo()
{
    // Found by the structure fuzzer (seed 2569). Any Space switch dismisses the undo toast, so the
    // move has to bring a tab *into* the Space on screen: today that is only the TabManager API
    // (automation, future multi-window); the sidebar only moves tabs out of the Space on screen.
    Ravel::TabManager m;
    m.setAutoSaveEnabled(false);
    int const fromDefault = m.createTab(QStringLiteral("https://moved.example/"), false);
    QString const work = m.createWorkspace(QStringLiteral("Work"));
    m.switchWorkspace(work);
    int const workTab = m.createTab(QStringLiteral("https://work.example/"), true);
    m.moveTabToWorkspace(fromDefault, work, { { QStringLiteral("confirmBoundary"), true } });
    m.closeTab(workTab); // the moved tab becomes the active one in Work
    bool const setupOk = m.activeTabId() == fromDefault;
    m.undoLastWorkspaceMove(); // the tab goes back to "default", Work stays on screen
    auto const* active = m.tabById(m.activeTabId());
    bool const activeOnScreen = active && (active->isEssential || active->workspaceId == m.activeWorkspaceId());
    if (!setupOk)
        std::cout << "  (setup note: the moved tab did not become active)\n";
    known_bug(!setupOk || activeOnScreen, "RAV56-DND-2",
        "undoing a move into the Space on screen leaves the active tab in another Space");
}

// ---------------------------------------------------------------------------------------------
// Bug: QML reads `Theme.darkMode`, which does not exist (Theme.qml defines `dark`). The
// expression is always undefined, so every dark-mode branch takes the light-mode value: popover
// opacity in CommandPalette/FindBar/HistoryPopover, the onboarding scrim, Vim hint borders.
// The check is general: every `Theme.<name>` used in QML must be declared in Theme.qml.
// ---------------------------------------------------------------------------------------------

#ifndef RAVEL_REPO_ROOT_DIR
#    define RAVEL_REPO_ROOT_DIR "."
#endif

QStringList undeclared_singleton_members(QString const& singleton)
{
    QDir const qmlRoot(QStringLiteral(RAVEL_REPO_ROOT_DIR "/shell/qml"));
    QFile defFile(qmlRoot.filePath(singleton + QStringLiteral(".qml")));
    if (!defFile.open(QIODevice::ReadOnly))
        return { QStringLiteral("<cannot read %1.qml>").arg(singleton) };
    QString const def = QString::fromUtf8(defFile.readAll());
    QSet<QString> declared;
    static QRegularExpression const declRe(QStringLiteral(
        R"((?:^|\n)\s*(?:readonly\s+)?(?:default\s+)?(?:property\s+[A-Za-z_<>.]+|function|signal)\s+([A-Za-z_][A-Za-z0-9_]*))"));
    for (auto it = declRe.globalMatch(def); it.hasNext();)
        declared.insert(it.next().captured(1));

    QSet<QString> missing;
    QRegularExpression const useRe(QStringLiteral(R"(\b%1\.([A-Za-z_][A-Za-z0-9_]*))").arg(singleton));
    QStringList pending { qmlRoot.absolutePath() };
    while (!pending.isEmpty()) {
        QDir const dir(pending.takeLast());
        for (QFileInfo const& fi : dir.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot)) {
            if (fi.isDir()) {
                pending.append(fi.absoluteFilePath());
                continue;
            }
            if (fi.suffix() != QStringLiteral("qml") && fi.suffix() != QStringLiteral("js"))
                continue;
            QFile f(fi.absoluteFilePath());
            if (!f.open(QIODevice::ReadOnly))
                continue;
            QString const text = QString::fromUtf8(f.readAll());
            for (auto it = useRe.globalMatch(text); it.hasNext();) {
                QString const name = it.next().captured(1);
                if (!declared.contains(name))
                    missing.insert(QStringLiteral("%1.%2 (%3)").arg(singleton, name, fi.fileName()));
            }
        }
    }
    QStringList out(missing.begin(), missing.end());
    out.sort();
    return out;
}

void bug_qml_theme_dark_mode_undefined()
{
    QStringList const missing = undeclared_singleton_members(QStringLiteral("Theme"))
        + undeclared_singleton_members(QStringLiteral("Motion"));
    if (!missing.isEmpty())
        std::cout << "  undeclared: " << missing.join(QStringLiteral(", ")).toStdString() << '\n';
    known_bug(missing.isEmpty(), "RAV56-QML-1",
        "QML reads Theme.darkMode, which Theme.qml never declares, so dark-mode branches always use light values");
}

// ---------------------------------------------------------------------------------------------
// Structure fuzzer: random sidebar operations, then model invariants and a session round trip.
// ---------------------------------------------------------------------------------------------

struct Violation {
    QString kind;
    QString detail;
};

QVector<Violation> check_invariants(Ravel::TabManager const& m)
{
    QVector<Violation> out;
    auto add = [&](QString const& kind, QString const& detail) { out.append({ kind, detail }); };

    QSet<int> ids;
    QSet<QString> wsIds;
    for (auto const& ws : m.workspaces())
        wsIds.insert(ws.id);
    for (auto const& t : m.tabs()) {
        if (ids.contains(t.id))
            add(QStringLiteral("duplicate-tab-id"), QString::number(t.id));
        ids.insert(t.id);
    }

    if (m.tabs().isEmpty() != (m.activeTabId() < 0))
        add(QStringLiteral("active-tab"), QStringLiteral("tabs=%1 active=%2").arg(m.tabs().size()).arg(m.activeTabId()));
    else if (m.activeTabId() >= 0 && !ids.contains(m.activeTabId()))
        add(QStringLiteral("active-tab-missing"), QString::number(m.activeTabId()));
    if (!wsIds.contains(m.activeWorkspaceId()))
        add(QStringLiteral("active-space-missing"), m.activeWorkspaceId());
    if (auto const* active = m.tabById(m.activeTabId()); active && !active->isEssential && active->workspaceId != m.activeWorkspaceId())
        add(QStringLiteral("active-tab-outside-current-space"),
            QStringLiteral("tab %1 ws=%2 current=%3").arg(active->id).arg(active->workspaceId, m.activeWorkspaceId()));

    for (auto const& t : m.tabs()) {
        QString const tag = QStringLiteral("tab %1").arg(t.id);
        if (!t.isEssential && !wsIds.contains(t.workspaceId))
            add(QStringLiteral("tab-space-missing"), tag + QStringLiteral(" ws=") + t.workspaceId);
        if (!t.groupId.isEmpty()) {
            auto const* g = m.groupById(t.groupId);
            if (!g) {
                add(QStringLiteral("tab-folder-missing"), tag + QStringLiteral(" group=") + t.groupId);
            } else {
                if (t.isEssential)
                    add(QStringLiteral("essential-in-folder"), tag + QStringLiteral(" group=") + t.groupId);
                else if (g->workspaceId != t.workspaceId)
                    add(QStringLiteral("tab-folder-space-mismatch"), tag + QStringLiteral(" tabWs=%1 folderWs=%2").arg(t.workspaceId, g->workspaceId));
                if (!t.isEssential && g->isPinned != t.isPinned)
                    add(QStringLiteral("tab-folder-pinned-mismatch"), tag + QStringLiteral(" tabPinned=%1 folderPinned=%2").arg(t.isPinned).arg(g->isPinned));
            }
        }
        if (!t.stackId.isEmpty()) {
            auto const* s = m.stackById(t.stackId);
            if (!s)
                add(QStringLiteral("tab-stack-missing"), tag + QStringLiteral(" stack=") + t.stackId);
            else if (!s->memberTabIds.contains(t.id))
                add(QStringLiteral("tab-stack-backref"), tag + QStringLiteral(" stack=") + t.stackId);
        }
        if (!t.splitGroupId.isEmpty()) {
            auto const* sg = m.splitGroupById(t.splitGroupId);
            if (!sg)
                add(QStringLiteral("tab-split-missing"), tag + QStringLiteral(" split=") + t.splitGroupId);
            else if (!sg->paneTabIds.contains(t.id))
                add(QStringLiteral("tab-split-backref"), tag + QStringLiteral(" split=") + t.splitGroupId);
        }
    }

    for (auto const& s : m.stacks()) {
        if (s.memberTabIds.isEmpty())
            add(QStringLiteral("stack-empty"), s.id);
        QSet<QString> groupsSeen;
        QSet<QString> wsSeen;
        for (int id : s.memberTabIds) {
            auto const* t = m.tabById(id);
            if (!t) {
                add(QStringLiteral("stack-member-missing"), QStringLiteral("%1 member %2").arg(s.id).arg(id));
                continue;
            }
            if (t->stackId != s.id)
                add(QStringLiteral("stack-member-backref"), QStringLiteral("%1 member %2 has stack '%3'").arg(s.id).arg(id).arg(t->stackId));
            if (t->isEssential != s.isEssential)
                add(QStringLiteral("stack-essential-mismatch"), QStringLiteral("%1 member %2").arg(s.id).arg(id));
            if (!s.isEssential && !t->isPinned)
                add(QStringLiteral("stack-member-not-pinned"), QStringLiteral("%1 member %2").arg(s.id).arg(id));
            groupsSeen.insert(t->groupId);
            wsSeen.insert(t->workspaceId);
        }
        if (!s.isEssential && groupsSeen.size() > 1)
            add(QStringLiteral("stack-split-across-folders"), s.id);
        if (!s.isEssential && wsSeen.size() > 1)
            add(QStringLiteral("stack-split-across-spaces"), s.id);
    }

    for (auto const& sg : m.splitGroups()) {
        if (sg.paneTabIds.size() < 2)
            add(QStringLiteral("split-under-two-panes"), QStringLiteral("%1 panes=%2").arg(sg.id).arg(sg.paneTabIds.size()));
        if (!sg.paneRatios.isEmpty() && sg.paneRatios.size() != sg.paneTabIds.size())
            add(QStringLiteral("split-ratio-count"), sg.id);
        for (int id : sg.paneTabIds) {
            auto const* t = m.tabById(id);
            if (!t)
                add(QStringLiteral("split-pane-missing"), QStringLiteral("%1 pane %2").arg(sg.id).arg(id));
            else if (t->splitGroupId != sg.id)
                add(QStringLiteral("split-pane-backref"), QStringLiteral("%1 pane %2").arg(sg.id).arg(id));
            else if (t->workspaceId != sg.workspaceId)
                add(QStringLiteral("split-pane-space-mismatch"), QStringLiteral("%1 pane %2 ws=%3 split ws=%4").arg(sg.id).arg(id).arg(t->workspaceId, sg.workspaceId));
        }
    }

    for (auto const& g : m.groups()) {
        if (!wsIds.contains(g.workspaceId))
            add(QStringLiteral("folder-space-missing"), g.id + QStringLiteral(" ws=") + g.workspaceId);
        if (!g.parentGroupId.isEmpty()) {
            auto const* p = m.groupById(g.parentGroupId);
            if (!p)
                add(QStringLiteral("folder-parent-missing"), g.id);
            else if (p->workspaceId != g.workspaceId)
                add(QStringLiteral("folder-parent-space-mismatch"), g.id);
            QSet<QString> seen { g.id };
            QString cur = g.parentGroupId;
            while (!cur.isEmpty()) {
                if (seen.contains(cur)) {
                    add(QStringLiteral("folder-cycle"), g.id);
                    break;
                }
                seen.insert(cur);
                auto const* pg = m.groupById(cur);
                cur = pg ? pg->parentGroupId : QString();
            }
        }
    }

    QHash<QString, int> slotSeen;
    for (QString const& key : m.essentialSlots()) {
        slotSeen[key] += 1;
        if (key.startsWith(QStringLiteral("tab:"))) {
            auto const* t = m.tabById(key.mid(4).toInt());
            if (!t || !t->isEssential || !t->stackId.isEmpty())
                add(QStringLiteral("essential-slot-dangling"), key);
        } else if (key.startsWith(QStringLiteral("stack:"))) {
            auto const* s = m.stackById(key.mid(6));
            if (!s || !s->isEssential)
                add(QStringLiteral("essential-slot-dangling"), key);
        }
    }
    for (auto it = slotSeen.constBegin(); it != slotSeen.constEnd(); ++it) {
        if (it.value() > 1)
            add(QStringLiteral("essential-slot-duplicate"), it.key());
    }
    for (auto const& t : m.tabs()) {
        if (!t.isEssential)
            continue;
        QString const key = t.stackId.isEmpty() ? QStringLiteral("tab:%1").arg(t.id) : QStringLiteral("stack:%1").arg(t.stackId);
        if (!slotSeen.contains(key))
            add(QStringLiteral("essential-without-slot"), QStringLiteral("tab %1").arg(t.id));
    }
    return out;
}

// A structural projection of the model that a save and restore must keep.
QString structure_fingerprint(Ravel::TabManager const& m)
{
    QStringList lines;
    for (auto const& ws : m.workspaces())
        lines << QStringLiteral("ws %1 '%2'").arg(ws.id, ws.name);
    for (auto const& g : m.groups())
        lines << QStringLiteral("folder %1 '%2' ws=%3 pinned=%4 parent=%5").arg(g.id, g.name, g.workspaceId).arg(g.isPinned).arg(g.parentGroupId);
    for (auto const& s : m.stacks()) {
        QStringList members;
        for (int id : s.memberTabIds)
            members << QString::number(id);
        lines << QStringLiteral("stack %1 ess=%2 ws=%3 [%4]").arg(s.id).arg(s.isEssential).arg(s.workspaceId, members.join(QLatin1Char(',')));
    }
    for (auto const& sg : m.splitGroups()) {
        QStringList panes;
        for (int id : sg.paneTabIds)
            panes << QString::number(id);
        lines << QStringLiteral("split %1 ws=%2 pinned=%3 folder=%4 [%5]").arg(sg.id, sg.workspaceId).arg(sg.isPinned).arg(sg.groupId, panes.join(QLatin1Char(',')));
    }
    lines << QStringLiteral("slots %1").arg(m.essentialSlots().join(QLatin1Char(',')));
    for (auto const& t : m.tabs()) {
        if (t.agentOpened)
            continue;
        lines << QStringLiteral("tab %1 %2 ws=%3 folder=%4 stack=%5 split=%6 pinned=%7 ess=%8")
                     .arg(t.id)
                     .arg(t.url, t.workspaceId, t.groupId, t.stackId, t.splitGroupId)
                     .arg(t.isPinned)
                     .arg(t.isEssential);
    }
    lines << QStringLiteral("activeSpace %1").arg(m.activeWorkspaceId());
    return lines.join(QLatin1Char('\n'));
}

struct FuzzState {
    QRandomGenerator rng;
    QStringList log;
    int urlCounter { 0 };

    explicit FuzzState(quint32 seed)
        : rng(seed)
    {
    }
    int pick(int n) { return n <= 0 ? 0 : static_cast<int>(rng.bounded(n)); }
    bool coin() { return rng.bounded(2) == 0; }
};

int random_tab(FuzzState& st, Ravel::TabManager const& m)
{
    if (m.tabs().isEmpty())
        return -1;
    return m.tabs().at(st.pick(static_cast<int>(m.tabs().size()))).id;
}

QString random_group(FuzzState& st, Ravel::TabManager const& m)
{
    if (m.groups().isEmpty())
        return {};
    return m.groups().at(st.pick(static_cast<int>(m.groups().size()))).id;
}

QString random_stack(FuzzState& st, Ravel::TabManager const& m)
{
    if (m.stacks().isEmpty())
        return {};
    return m.stacks().at(st.pick(static_cast<int>(m.stacks().size()))).id;
}

QString random_split(FuzzState& st, Ravel::TabManager const& m)
{
    if (m.splitGroups().isEmpty())
        return {};
    return m.splitGroups().at(st.pick(static_cast<int>(m.splitGroups().size()))).id;
}

QString random_space(FuzzState& st, Ravel::TabManager const& m)
{
    if (m.workspaces().isEmpty())
        return {};
    return m.workspaces().at(st.pick(static_cast<int>(m.workspaces().size()))).id;
}

void random_op(FuzzState& st, Ravel::TabManager& m)
{
    int const op = st.pick(30);
    auto url = [&]() { return QStringLiteral("https://site%1.example/").arg(++st.urlCounter); };
    switch (op) {
    case 0:
    case 1: {
        QString const u = url();
        int const id = m.createTab(u, st.coin());
        st.log << QStringLiteral("createTab(%1) -> %2").arg(u).arg(id);
        break;
    }
    case 2: {
        QString const ws = random_space(st, m);
        int const id = m.createTabInWorkspace(ws, url(), st.coin());
        st.log << QStringLiteral("createTabInWorkspace(%1) -> %2").arg(ws).arg(id);
        break;
    }
    case 3: {
        QString const g = random_group(st, m);
        if (g.isEmpty())
            break;
        int const id = m.createTabInGroup(g, url(), st.coin());
        st.log << QStringLiteral("createTabInGroup(%1) -> %2").arg(g).arg(id);
        break;
    }
    case 4: {
        bool const pinned = st.coin();
        QString const parent = st.coin() ? random_group(st, m) : QString();
        QString const g = m.createGroup(QStringLiteral("F%1").arg(st.urlCounter++), pinned, QColor(), parent);
        st.log << QStringLiteral("createGroup(pinned=%1, parent=%2) -> %3").arg(pinned).arg(parent, g);
        break;
    }
    case 5: {
        int const t = random_tab(st, m);
        bool const ok = m.closeTab(t);
        st.log << QStringLiteral("closeTab(%1) -> %2").arg(t).arg(ok);
        break;
    }
    case 6: {
        QString const g = random_group(st, m);
        if (g.isEmpty())
            break;
        bool const ok = m.closeGroup(g);
        st.log << QStringLiteral("closeGroup(%1) -> %2").arg(g).arg(ok);
        break;
    }
    case 7: {
        int const a = random_tab(st, m);
        int const b = random_tab(st, m);
        QString const s = m.stackTabs(a, b);
        st.log << QStringLiteral("stackTabs(%1, %2) -> %3").arg(a).arg(b).arg(s);
        break;
    }
    case 8: {
        int const t = random_tab(st, m);
        bool const ok = m.unstackTab(t);
        st.log << QStringLiteral("unstackTab(%1) -> %2").arg(t).arg(ok);
        break;
    }
    case 9: {
        int const a = random_tab(st, m);
        int const b = random_tab(st, m);
        QString const s = m.splitTabs(a, b, st.coin(), st.coin());
        st.log << QStringLiteral("splitTabs(%1, %2) -> %3").arg(a).arg(b).arg(s);
        break;
    }
    case 10: {
        int const t = random_tab(st, m);
        bool const ok = m.unsplitTab(t);
        st.log << QStringLiteral("unsplitTab(%1) -> %2").arg(t).arg(ok);
        break;
    }
    case 11: {
        int const t = random_tab(st, m);
        bool const pinned = st.coin();
        m.setTabPinned(t, pinned);
        st.log << QStringLiteral("setTabPinned(%1, %2)").arg(t).arg(pinned);
        break;
    }
    case 12: {
        int const t = random_tab(st, m);
        QString const g = st.pick(4) == 0 ? QString() : random_group(st, m);
        m.setTabGroup(t, g);
        st.log << QStringLiteral("setTabGroup(%1, '%2')").arg(t).arg(g);
        break;
    }
    case 13: {
        int const t = random_tab(st, m);
        bool const ess = st.coin();
        m.setTabEssential(t, ess);
        st.log << QStringLiteral("setTabEssential(%1, %2)").arg(t).arg(ess);
        break;
    }
    case 14: {
        int const t = random_tab(st, m);
        bool const ok = m.moveTabToPinned(t, st.pick(5) - 1);
        st.log << QStringLiteral("moveTabToPinned(%1) -> %2").arg(t).arg(ok);
        break;
    }
    case 15: {
        int const t = random_tab(st, m);
        bool const ok = m.moveTabToToday(t, st.pick(5) - 1);
        st.log << QStringLiteral("moveTabToToday(%1) -> %2").arg(t).arg(ok);
        break;
    }
    case 16: {
        int const a = random_tab(st, m);
        int const b = random_tab(st, m);
        bool const after = st.coin();
        bool const ok = m.reorderTabRelative(a, b, after);
        st.log << QStringLiteral("reorderTabRelative(%1, %2, %3) -> %4").arg(a).arg(b).arg(after).arg(ok);
        break;
    }
    case 17: {
        int const t = random_tab(st, m);
        QString const ws = random_space(st, m);
        QVariantMap opts { { QStringLiteral("confirmBoundary"), true } };
        if (st.coin())
            opts.insert(QStringLiteral("section"), st.coin() ? QStringLiteral("pinned") : QStringLiteral("today"));
        QVariantMap const r = m.moveTabToWorkspace(t, ws, opts);
        st.log << QStringLiteral("moveTabToWorkspace(%1, %2) -> %3").arg(t).arg(ws).arg(r.value(QStringLiteral("ok")).toBool());
        break;
    }
    case 18: {
        QString const s = random_stack(st, m);
        QString const ws = random_space(st, m);
        if (s.isEmpty())
            break;
        QVariantMap const r = m.moveStackToWorkspace(s, ws, { { QStringLiteral("confirmBoundary"), true } });
        st.log << QStringLiteral("moveStackToWorkspace(%1, %2) -> %3").arg(s, ws).arg(r.value(QStringLiteral("ok")).toBool());
        break;
    }
    case 19: {
        QString const g = random_group(st, m);
        QString const ws = random_space(st, m);
        if (g.isEmpty())
            break;
        QVariantMap const r = m.moveGroupToWorkspace(g, ws, { { QStringLiteral("confirmBoundary"), true } });
        st.log << QStringLiteral("moveGroupToWorkspace(%1, %2) -> %3").arg(g, ws).arg(r.value(QStringLiteral("ok")).toBool());
        break;
    }
    case 20: {
        QString const sg = random_split(st, m);
        QString const ws = random_space(st, m);
        if (sg.isEmpty())
            break;
        QVariantMap const r = m.moveSplitGroupToWorkspace(sg, ws, { { QStringLiteral("confirmBoundary"), true } });
        st.log << QStringLiteral("moveSplitGroupToWorkspace(%1, %2) -> %3").arg(sg, ws).arg(r.value(QStringLiteral("ok")).toBool());
        break;
    }
    case 21: {
        if (m.workspaces().size() >= 4)
            break;
        QString const ws = m.createWorkspace(QStringLiteral("Space %1").arg(st.urlCounter++));
        st.log << QStringLiteral("createWorkspace -> %1").arg(ws);
        break;
    }
    case 22: {
        QString const ws = random_space(st, m);
        bool const ok = m.deleteWorkspace(ws);
        st.log << QStringLiteral("deleteWorkspace(%1) -> %2").arg(ws).arg(ok);
        break;
    }
    case 23: {
        QString const ws = random_space(st, m);
        bool const ok = m.switchWorkspace(ws);
        st.log << QStringLiteral("switchWorkspace(%1) -> %2").arg(ws).arg(ok);
        break;
    }
    case 24: {
        QString const sg = random_split(st, m);
        QString const g = st.coin() ? random_group(st, m) : QString();
        if (sg.isEmpty())
            break;
        bool const ok = m.setSplitGroupFolder(sg, g);
        st.log << QStringLiteral("setSplitGroupFolder(%1, '%2') -> %3").arg(sg, g).arg(ok);
        break;
    }
    case 25: {
        QString const s = random_stack(st, m);
        if (s.isEmpty())
            break;
        bool const ok = m.closeStack(s);
        st.log << QStringLiteral("closeStack(%1) -> %2").arg(s).arg(ok);
        break;
    }
    case 26: {
        int const id = m.reopenLastClosedTab();
        st.log << QStringLiteral("reopenLastClosedTab -> %1").arg(id);
        break;
    }
    case 27: {
        bool const ok = m.undoLastWorkspaceMove();
        st.log << QStringLiteral("undoLastWorkspaceMove -> %1").arg(ok);
        break;
    }
    case 28: {
        QString const g = random_group(st, m);
        if (g.isEmpty())
            break;
        bool const pinned = st.coin();
        bool const ok = m.setGroupPinned(g, pinned);
        st.log << QStringLiteral("setGroupPinned(%1, %2) -> %3").arg(g).arg(pinned).arg(ok);
        break;
    }
    case 29: {
        int const t = random_tab(st, m);
        int const id = m.duplicateTab(t);
        st.log << QStringLiteral("duplicateTab(%1) -> %2").arg(t).arg(id);
        break;
    }
    }
}

int run_fuzz(int sessions, int steps, int firstSeed)
{
    QMap<QString, QString> firstByKind;
    for (int s = 0; s < sessions; ++s) {
        quint32 const seed = static_cast<quint32>(firstSeed + s);
        FuzzState st(seed);
        Ravel::TabManager m;
        m.setAutoSaveEnabled(false);
        m.createTab(QStringLiteral("https://start.example/"), true);
        for (int i = 0; i < steps; ++i) {
            random_op(st, m);
            if (traceMode) {
                auto const* a = m.tabById(m.activeTabId());
                std::cout << "  " << i << ": " << st.log.last().toStdString() << "   [active=" << m.activeTabId()
                          << (a ? (" ws=" + a->workspaceId.toStdString() + (a->isEssential ? " ess" : "")) : std::string(" none"))
                          << " current=" << m.activeWorkspaceId().toStdString() << "]\n";
            }
            QVector<Violation> const bad = check_invariants(m);
            QString kindHit;
            for (auto const& v : bad) {
                if (!firstByKind.contains(v.kind)) {
                    QStringList const tail = st.log.mid(std::max<qsizetype>(0, st.log.size() - 12));
                    firstByKind.insert(v.kind, QStringLiteral("seed=%1 step=%2 %3\n      last ops:\n        %4")
                                                   .arg(seed)
                                                   .arg(i)
                                                   .arg(v.detail, tail.join(QStringLiteral("\n        "))));
                }
                kindHit = v.kind;
            }
            if (!kindHit.isEmpty())
                break;

            if (i % 10 == 9) {
                QJsonObject const saved = m.serializeSessionToJson();
                Ravel::TabManager restored;
                restored.setAutoSaveEnabled(false);
                bool const ok = restored.restoreSessionFromJson(saved);
                QString const before = structure_fingerprint(m);
                QString const after = ok ? structure_fingerprint(restored) : QStringLiteral("<restore failed>");
                if (before != after) {
                    QString const kind = ok ? QStringLiteral("session-round-trip") : QStringLiteral("session-restore-failed");
                    if (!firstByKind.contains(kind)) {
                        QStringList const b = before.split(QLatin1Char('\n'));
                        QStringList const a = after.split(QLatin1Char('\n'));
                        QStringList diff;
                        for (auto const& line : b)
                            if (!a.contains(line))
                                diff << QStringLiteral("- ") + line;
                        for (auto const& line : a)
                            if (!b.contains(line))
                                diff << QStringLiteral("+ ") + line;
                        QStringList const tail = st.log.mid(std::max<qsizetype>(0, st.log.size() - 12));
                        firstByKind.insert(kind, QStringLiteral("seed=%1 step=%2\n      diff:\n        %3\n      last ops:\n        %4")
                                                     .arg(seed)
                                                     .arg(i)
                                                     .arg(diff.mid(0, 12).join(QStringLiteral("\n        ")), tail.join(QStringLiteral("\n        "))));
                    }
                    break;
                }
            }
        }
    }
    if (firstByKind.isEmpty()) {
        std::cout << "fuzz: " << sessions << " sessions x " << steps << " steps, no invariant breaks\n";
        return 0;
    }
    std::cout << "fuzz: " << firstByKind.size() << " kind(s) of invariant break:\n";
    for (auto it = firstByKind.constBegin(); it != firstByKind.constEnd(); ++it)
        std::cout << "  [" << it.key().toStdString() << "] " << it.value().toStdString() << '\n';
    return 1;
}

}

int main(int argc, char* argv[])
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);

    int fuzzSessions = 0;
    int fuzzSteps = 120;
    int fuzzSeed = 1000;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--strict") == 0)
            strictMode = true;
        else if (std::strcmp(argv[i], "--fuzz") == 0 && i + 1 < argc)
            fuzzSessions = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--steps") == 0 && i + 1 < argc)
            fuzzSteps = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--trace") == 0)
            traceMode = true;
        else if (std::strcmp(argv[i], "--seed") == 0 && i + 1 < argc)
            fuzzSeed = std::atoi(argv[++i]);
    }
    if (fuzzSessions > 0)
        return run_fuzz(fuzzSessions, fuzzSteps, fuzzSeed);

    bug_config_quoted_space_key_rejected();
    bug_config_inline_table_ignored();
    bug_config_unicode_escape_mangled();
    bug_config_dotted_key_ignored();
    bug_qml_theme_dark_mode_undefined();
    bug_session_only_agent_tabs_loses_spaces();
    bug_reopen_closed_tab_keeps_stale_pinned_flag();
    bug_delete_space_holding_active_tab_after_undo();

    std::cout << "ravel-known-bugs-tests: " << xfailCount << " known bug(s) still reproduce, "
              << xpassCount << " look fixed\n";
    if (xpassCount > 0)
        return 1;
    if (strictMode && xfailCount > 0)
        return 1;
    return 0;
}
