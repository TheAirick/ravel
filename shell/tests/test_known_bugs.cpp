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
#include "lifecycle/DiscardSnapshot.h"
#include "media/MediaController.h"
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
#include <utility>

namespace {

int xfailCount = 0;
int xpassCount = 0;
bool strictMode = false;
bool traceMode = false;

// `fixed` is true once the bug no longer reproduces.
[[maybe_unused]] void known_bug(bool fixed, char const* id, char const* what)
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

// RAV56-CFG-1..4 (the shell's hand-written TOML subset read valid TOML differently from raveld)
// were fixed by RAV-57 C1/M2 (toml++); their checks now live in test_tab_model.cpp
// (test_config_reads_toml_like_raveld).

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

    if (m.tabs().isEmpty() && m.activeTabId() >= 0)
        add(QStringLiteral("active-tab"), QStringLiteral("tabs=0 active=%1").arg(m.activeTabId()));
    else if (m.activeTabId() < 0 && m.startPageState() == QLatin1String("none"))
        add(QStringLiteral("active-tab-no-start-page"), QStringLiteral("tabs=%1 active=%2 state=%3").arg(m.tabs().size()).arg(m.activeTabId()).arg(m.startPageState()));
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
        if (!sg.isValid())
            add(QStringLiteral("split-shape"), sg.id);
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
        for (int i = 0; i < sg.paneTabIds.size(); ++i)
            panes << QStringLiteral("%1:%2").arg(sg.paneTabIds.at(i)).arg(sg.paneRatios.at(i), 0, 'f', 3);
        QStringList linesOfPages;
        for (int i = 0; i < sg.lineCounts.size(); ++i)
            linesOfPages << QStringLiteral("%1:%2").arg(sg.lineCounts.at(i)).arg(sg.lineRatios.at(i), 0, 'f', 3);
        lines << QStringLiteral("split %1 ws=%2 pinned=%3 folder=%4 [%5] %6 [%7]")
                     .arg(sg.id, sg.workspaceId).arg(sg.isPinned)
                     .arg(sg.groupId, panes.join(QLatin1Char(',')), sg.columns ? QStringLiteral("columns") : QStringLiteral("rows"), linesOfPages.join(QLatin1Char(',')));
    }
    lines << QStringLiteral("slots %1").arg(m.essentialSlots().join(QLatin1Char(',')));
    for (auto const& t : m.tabs()) {
        if ((t.agentOpened && !t.leftForUser) || t.isDraftTab)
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
    int any(QVector<int> const& ids) { return ids.isEmpty() ? -1 : ids.at(pick(static_cast<int>(ids.size()))); }
    // What an action itself got wrong.
    QStringList wrong;
};

QString random_side(FuzzState& st)
{
    static QStringList const sides { QStringLiteral("left"), QStringLiteral("right"), QStringLiteral("up"), QStringLiteral("down") };
    return sides.at(st.pick(4));
}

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
    int const op = st.pick(38);
    auto url = [&]() { return QStringLiteral("https://site%1.example/").arg(++st.urlCounter); };
    switch (op) {
    case 33: {
        int const t = random_tab(st, m);
        QString const side = random_side(st);
        bool const ok = m.moveSplitPane(t, side);
        st.log << QStringLiteral("moveSplitPane(%1, %2) -> %3").arg(t).arg(side).arg(ok);
        break;
    }
    // RAV-309: pages above each other. A drop gives exactly what its preview said.
    case 34:
    case 35: {
        QString const in = random_split(st, m);
        int const target = !in.isEmpty() && st.pick(4) > 0 ? st.any(m.splitGroupById(in)->paneTabIds) : random_tab(st, m);
        int const t = random_tab(st, m);
        QString const side = random_side(st);
        QVariantMap const said = m.dropPreview(target, t, side);
        QString const sg = m.placeBesidePage(target, t, side);
        st.log << QStringLiteral("placeBesidePage(%1, %2, %3) -> %4").arg(target).arg(t).arg(side, sg);
        if (sg.isEmpty() != !said.value(QStringLiteral("reason")).toString().isEmpty())
            st.wrong << QStringLiteral("drop-not-as-shown: said \"%1\"").arg(said.value(QStringLiteral("reason")).toString());
        break;
    }
    case 36: {
        QString const id = random_split(st, m);
        if (id.isEmpty())
            break;
        auto const pages = m.splitGroupById(id)->paneTabIds;
        int const a = st.any(pages);
        int const b = st.any(pages);
        if (st.coin()) {
            bool const ok = m.tradeSplitPanes(a, b);
            st.log << QStringLiteral("tradeSplitPanes(%1, %2) -> %3").arg(a).arg(b).arg(ok);
        } else {
            qreal const share = st.pick(120) / 100.0 - 0.1;
            bool const ok = m.resizeSplit(id, a, b, share);
            st.log << QStringLiteral("resizeSplit(%1, %2, %3, %4) -> %5").arg(id).arg(a).arg(b).arg(share).arg(ok);
        }
        break;
    }
    case 37: {
        QVariantList ids;
        QStringList names;
        for (int i = 0, n = 2 + st.pick(3); i < n; ++i) {
            ids << random_tab(st, m);
            names << ids.last().toString();
        }
        QString const sg = m.layOutTabs(ids, st.coin());
        st.log << QStringLiteral("layOutTabs(%1) -> %2").arg(names.join(QLatin1Char(' ')), sg);
        break;
    }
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
    case 30: {
        QString const sg = random_split(st, m);
        if (sg.isEmpty())
            break;
        bool const ok = m.closeSplitGroup(sg);
        st.log << QStringLiteral("closeSplitGroup(%1) -> %2").arg(sg).arg(ok);
        break;
    }
    case 31: {
        int const n = m.clearTodayTabs();
        st.log << QStringLiteral("clearTodayTabs -> %1").arg(n);
        break;
    }
    case 32: {
        int const n = m.undoLastArchive();
        st.log << QStringLiteral("undoLastArchive -> %1").arg(n);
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
            QVector<Violation> bad = check_invariants(m);
            for (QString const& wrong : std::exchange(st.wrong, {}))
                bad.append({ wrong.section(QLatin1Char(':'), 0, 0), wrong });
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

// RAV-62 Scenario 20: fuzz guard for sidebar player rules (play, pause, switch tab/Space, PiP,
// sleep, close). After every step:
//   - every visible item is qualified (or currently in PiP);
//   - pausing the tab on screen never adds any tab to visibleTabIds();
//   - Sandboxed Space media never leaks to another Space or MPRIS.
int run_media_fuzz(int sessions, int steps, int firstSeed)
{
    QMap<QString, QString> firstByKind;
    auto record = [&](QString const& kind, quint32 seed, int step, QString const& detail, QStringList const& log) {
        if (firstByKind.contains(kind))
            return;
        QStringList const tail = log.mid(std::max<qsizetype>(0, log.size() - 12));
        firstByKind.insert(kind, QStringLiteral("seed=%1 step=%2 %3\n      last ops:\n        %4")
                                     .arg(seed).arg(step).arg(detail, tail.join(QStringLiteral("\n        "))));
    };

    for (int s = 0; s < sessions; ++s) {
        quint32 const seed = static_cast<quint32>(firstSeed + s);
        QRandomGenerator rng(seed);
        Ravel::RavelConfig cfg(false);
        cfg.setMediaHideWhenWatching(true);
        cfg.setMediaAutoPip(false);
        cfg.setMediaLeftPaused(rng.bounded(2) == 0 ? QStringLiteral("show") : QStringLiteral("hide"));
        cfg.setMediaPausedElsewhere(rng.bounded(2) == 0 ? QStringLiteral("stay") : QStringLiteral("follow"));
        int const pe = rng.bounded(3);
        cfg.setMediaPlayingElsewhere(pe == 0 ? QStringLiteral("follow") : (pe == 1 ? QStringLiteral("stay") : QStringLiteral("pause")));
        int const kp = rng.bounded(3);
        cfg.setMediaKeepPaused(kp == 0 ? QStringLiteral("dismissed") : (kp == 1 ? QStringLiteral("1h") : QStringLiteral("off")));

        Ravel::TabManager tabs;
        tabs.setAutoSaveEnabled(false);
        tabs.setConfigForTesting(&cfg);
        Ravel::MediaController media;
        media.setConfigForTesting(&cfg);
        media.setTabManager(&tabs);

        QString const ws1 = tabs.currentWorkspaceId();
        QString const ws2 = tabs.createWorkspace(QStringLiteral("Space 2"));
        QString const wsSand = tabs.createWorkspace(QStringLiteral("Private"));
        cfg.setSpaceLoginsMode(wsSand, QStringLiteral("sandboxed"));
        QStringList const spaces { ws1, ws2, wsSand };

        tabs.createTabInWorkspace(ws1, QStringLiteral("https://home1.example/"), true);
        tabs.createTabInWorkspace(ws2, QStringLiteral("https://home2.example/"), false);
        tabs.createTabInWorkspace(wsSand, QStringLiteral("https://homesand.example/"), false);

        QSet<int> pausedHereByCard;
        QStringList log;
        int urlSeq = 1;

        auto pickTab = [&]() -> int {
            auto const& ts = tabs.tabs();
            if (ts.isEmpty())
                return -1;
            return ts.at(static_cast<int>(rng.bounded(ts.size()))).id;
        };
        auto checkCommon = [&](int step) -> bool {
            QVector<int> const vis = media.visibleTabIds();
            for (int id : vis) {
                if (!media.isQualifiedForTesting(id) && !(media.pipActive() && media.pipTabId() == id)) {
                    record(QStringLiteral("unqualified-shown"), seed, step,
                        QStringLiteral("unqualified tab %1 shown in visibleTabIds()").arg(id), log);
                    return false;
                }
            }
            QString const curWs = tabs.currentWorkspaceId();
            for (int id : vis) {
                auto const* t = tabs.tabById(id);
                if (t && !t->isEssential && tabs.isTabInSandboxedSpace(id) && t->workspaceId != curWs) {
                    record(QStringLiteral("sandbox-leak-space"), seed, step,
                        QStringLiteral("sandboxed tab %1 visible in space %2").arg(id).arg(curWs), log);
                    return false;
                }
            }
            if (int const mpris = media.mprisTabId(); mpris >= 0 && tabs.isTabInSandboxedSpace(mpris)) {
                record(QStringLiteral("sandbox-leak-mpris"), seed, step,
                    QStringLiteral("sandboxed tab %1 exposed via mprisTabId()").arg(mpris), log);
                return false;
            }
            return true;
        };

        for (int i = 0; i < steps; ++i) {
            int const op = rng.bounded(14);
            switch (op) {
            case 0: {
                QString const ws = spaces.at(rng.bounded(spaces.size()));
                int const id = tabs.createTabInWorkspace(ws, QStringLiteral("https://v.example/%1").arg(urlSeq++), false);
                log << QStringLiteral("open(%1 in %2)").arg(id).arg(ws);
                break;
            }
            case 1: {
                if (tabs.tabs().size() <= 1)
                    break;
                int const id = pickTab();
                tabs.closeTab(id);
                pausedHereByCard.remove(id);
                log << QStringLiteral("close(%1)").arg(id);
                break;
            }
            case 2: {
                int const id = pickTab();
                tabs.activateTab(id);
                log << QStringLiteral("activate(%1)").arg(id);
                break;
            }
            case 3: {
                QString const prevWs = tabs.currentWorkspaceId();
                QString const ws = spaces.at(rng.bounded(spaces.size()));
                tabs.switchWorkspace(ws);
                if (ws != prevWs)
                    pausedHereByCard.clear();
                log << QStringLiteral("switchWs(%1)").arg(ws);
                break;
            }
            case 4:
            case 5: {
                int const id = pickTab();
                if (id < 0)
                    break;
                auto const* t = tabs.tabById(id);
                if (!t || !t->isLoaded)
                    break;
                if (op == 4)
                    tabs.activateTab(id);
                int const kind = rng.bounded(4); // 0: normal, 1: 2s ding, 2: muted, 3: 15s qualified
                double const dur = (kind == 1) ? 2.0 : 600.0;
                bool const muted = (kind == 2);
                qint64 const played = (kind == 3) ? 15'000 : 0;
                pausedHereByCard.remove(id);
                media.setMediaStateForTesting(id, {
                    { QStringLiteral("title"), QStringLiteral("T%1").arg(id) },
                    { QStringLiteral("isPlaying"), true },
                    { QStringLiteral("isAudible"), !muted },
                    { QStringLiteral("isMuted"), muted },
                    { QStringLiteral("hasVideo"), kind != 1 },
                    { QStringLiteral("durationSec"), dur },
                    { QStringLiteral("playedMs"), played },
                });
                log << QStringLiteral("play(%1 kind=%2)").arg(id).arg(kind);
                break;
            }
            case 6: {
                // Pause the active tab on screen: must never add any tab to visibleTabIds().
                int const active = tabs.activeTabId();
                if (active < 0)
                    break;
                QSet<int> before;
                for (int id : media.visibleTabIds())
                    before.insert(id);
                bool const ended = rng.bounded(4) == 0;
                media.setMediaStateForTesting(active, {
                    { QStringLiteral("title"), QStringLiteral("T%1").arg(active) },
                    { QStringLiteral("isPlaying"), false },
                    { QStringLiteral("isAudible"), false },
                    { QStringLiteral("hasVideo"), true },
                    { QStringLiteral("ended"), ended },
                    { QStringLiteral("durationSec"), 600.0 },
                });
                for (int id : media.visibleTabIds()) {
                    if (!before.contains(id)) {
                        record(QStringLiteral("pause-added-card"), seed, i,
                            QStringLiteral("pausing active tab %1 immediately added %2").arg(active).arg(id), log);
                        i = steps;
                        break;
                    }
                }
                if (i >= steps)
                    break;
                QSet<int> wasPlaying;
                QSet<int> wasQualified;
                for (auto const& t : tabs.tabs()) {
                    if (media.isTabPlaying(t.id))
                        wasPlaying.insert(t.id);
                    if (media.isQualifiedForTesting(t.id))
                        wasQualified.insert(t.id);
                }
                media.advanceClockForTesting(Ravel::MediaController::kPauseHoldMs + 50);
                media.runHoldTickForTesting();
                for (int id : media.visibleTabIds()) {
                    if (before.contains(id))
                        continue;
                    // Advancing 350 ms can legitimately finish the 10 s qualification of an
                    // unrelated tab that was already playing before active was paused.
                    if (wasPlaying.contains(id) && !wasQualified.contains(id)
                        && media.isTabPlaying(id) && media.isQualifiedForTesting(id)) {
                        continue;
                    }
                    auto const* tt = tabs.tabById(id);
                    // Under playing_elsewhere=stay, an unrelated tab in another Space can become
                    // visible when its own 300 ms pause hold expires (via paused_elsewhere=follow
                    // or because it was paused here from its card).
                    bool const otherSpaceHoldExpired = id != active
                        && !wasPlaying.contains(id) && !media.isTabPlaying(id)
                        && !media.isPrivateMediaTab(id)
                        && tt && !tt->isEssential && tt->workspaceId != tabs.currentWorkspaceId()
                        && cfg.mediaPlayingElsewhere() == QStringLiteral("stay")
                        && (cfg.mediaPausedElsewhere() == QStringLiteral("follow")
                            || pausedHereByCard.contains(id));
                    if (otherSpaceHoldExpired)
                        continue;
                    record(QStringLiteral("pause-added-card-after-hold"), seed, i,
                        QStringLiteral("pausing active tab %1 added %2 after hold (wasPlaying=%3 wasQual=%4 nowPlaying=%5 nowQual=%6 pip=%7 activeNow=%8 pe=%9 pf=%10 kp=%11 lp=%12 tabWs=%13 curWs=%14 end=%15)")
                            .arg(active).arg(id)
                            .arg(wasPlaying.contains(id)).arg(wasQualified.contains(id))
                            .arg(media.isTabPlaying(id)).arg(media.isQualifiedForTesting(id))
                            .arg(media.pipTabId()).arg(tabs.activeTabId())
                            .arg(cfg.mediaPlayingElsewhere(), cfg.mediaPausedElsewhere(), cfg.mediaKeepPaused(), cfg.mediaLeftPaused(),
                                tt ? tt->workspaceId : QStringLiteral("none"), tabs.currentWorkspaceId())
                            .arg(media.isEndedForTesting(id)),
                        log);
                    i = steps;
                    break;
                }
                log << QStringLiteral("pauseActive(%1 ended=%2)").arg(active).arg(ended);
                break;
            }
            case 7: {
                QVector<int> const vis = media.visibleTabIds();
                if (vis.isEmpty())
                    break;
                int const id = vis.at(rng.bounded(vis.size()));
                if (!media.isTabPlaying(id))
                    pausedHereByCard.remove(id);
                else
                    pausedHereByCard.insert(id);
                media.togglePlayPauseItem(id);
                log << QStringLiteral("cardToggle(%1)").arg(id);
                break;
            }
            case 8: {
                if (rng.bounded(2) == 0) {
                    int const id = pickTab();
                    if (id >= 0) {
                        media.enterPip(id);
                        log << QStringLiteral("enterPip(%1)").arg(id);
                    }
                } else {
                    if (rng.bounded(2) == 0)
                        media.dismissPipManually();
                    else
                        media.returnToPipTab();
                    log << QStringLiteral("exitPip");
                }
                break;
            }
            case 9: {
                int const id = pickTab();
                if (id < 0 || id == tabs.activeTabId())
                    break;
                int const action = rng.bounded(3);
                if (action == 0) {
                    tabs.setTabLifecycleState(id, Ravel::LifecycleState::Frozen);
                    log << QStringLiteral("freeze(%1)").arg(id);
                } else if (action == 1) {
                    tabs.setTabLifecycleState(id, Ravel::LifecycleState::Awake);
                    log << QStringLiteral("thaw(%1)").arg(id);
                } else {
                    auto const* t = tabs.tabById(id);
                    if (t && t->isLoaded) {
                        Ravel::DiscardSnapshot snap;
                        snap.url = t->url;
                        snap.valid = true;
                        Ravel::CapturedMedia cm;
                        cm.tag = QStringLiteral("video");
                        cm.currentTime = 30.0;
                        cm.duration = 600.0;
                        snap.media.append(cm);
                        tabs.discardTabWithSnapshot(id, snap);
                        log << QStringLiteral("unload(%1)").arg(id);
                    }
                }
                break;
            }
            case 10: {
                QVector<int> const vis = media.visibleTabIds();
                if (vis.isEmpty())
                    break;
                int const id = vis.at(rng.bounded(vis.size()));
                media.dismissItem(id);
                log << QStringLiteral("dismiss(%1)").arg(id);
                break;
            }
            case 11: {
                int const choices[4] = { 100, 400, 3000, 11000 };
                int const dt = choices[rng.bounded(4)];
                media.advanceClockForTesting(dt);
                media.runHoldTickForTesting();
                log << QStringLiteral("clock(+%1)").arg(dt);
                break;
            }
            case 12: {
                QString const v = cfg.mediaLeftPaused() == QStringLiteral("show") ? QStringLiteral("hide") : QStringLiteral("show");
                cfg.setMediaLeftPaused(v);
                log << QStringLiteral("leftPaused=%1").arg(v);
                break;
            }
            case 13: {
                QString const v = cfg.mediaPausedElsewhere() == QStringLiteral("stay") ? QStringLiteral("follow") : QStringLiteral("stay");
                cfg.setMediaPausedElsewhere(v);
                log << QStringLiteral("pausedElsewhere=%1").arg(v);
                break;
            }
            }
            if (i >= steps)
                break;
            if (!checkCommon(i))
                break;
        }
    }

    if (firstByKind.isEmpty()) {
        std::cout << "media-fuzz: " << sessions << " sessions x " << steps << " steps, no invariant breaks\n";
        return 0;
    }
    std::cout << "media-fuzz: " << firstByKind.size() << " kind(s) of invariant break:\n";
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
    if (fuzzSessions > 0) {
        int const rc1 = run_fuzz(fuzzSessions, fuzzSteps, fuzzSeed);
        int const rc2 = run_media_fuzz(fuzzSessions, fuzzSteps, fuzzSeed);
        return (rc1 != 0 || rc2 != 0) ? 1 : 0;
    }

    std::cout << "ravel-known-bugs-tests: " << xfailCount << " known bug(s) still reproduce, "
              << xpassCount << " look fixed\n";
    if (xpassCount > 0)
        return 1;
    if (strictMode && xfailCount > 0)
        return 1;
    return 0;
}
