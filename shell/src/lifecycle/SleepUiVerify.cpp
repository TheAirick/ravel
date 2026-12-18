#include "lifecycle/SleepUiVerify.h"

#include "config/RavelConfig.h"
#include "lifecycle/TabLifecycleManager.h"
#include "lifecycle/TabMemorySampler.h"
#include "model/TabManager.h"
#include "rules/RulesManager.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJSValue>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QThread>
#include <QUrl>

#include <algorithm>
#include <functional>
#include <iostream>
#include <tuple>
#include <vector>

namespace Ravel {

namespace {

struct Checks {
    int failures { 0 };
    void step(QString const& name, bool ok, QString const& detail = QString())
    {
        QString const line = QStringLiteral("%1 %2%3").arg(ok ? QStringLiteral("PASS") : QStringLiteral("FAIL"), name,
            detail.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(detail));
        if (ok) {
            std::cout << line.toStdString() << "\n" << std::flush;
        } else {
            ++failures;
            std::cerr << line.toStdString() << "\n" << std::flush;
        }
    }
};

bool pumpUntil(std::function<bool()> const& pred, int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
        if (pred())
            return true;
        QThread::msleep(5);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 15);
    return pred();
}

void pumpMs(int ms)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(5);
    }
}

QQuickItem* findItem(QQuickItem* root, QString const& name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (QQuickItem* child : root->childItems()) {
        if (auto* found = findItem(child, name))
            return found;
    }
    return nullptr;
}

void findItemsWithPrefix(QQuickItem* root, QString const& prefix, QList<QQuickItem*>& out)
{
    if (!root)
        return;
    if (root->objectName().startsWith(prefix))
        out.append(root);
    for (QQuickItem* child : root->childItems())
        findItemsWithPrefix(child, prefix, out);
}

QObject* callObj(QObject* target, char const* method, QVariant a = {}, QVariant b = {})
{
    QVariant ret;
    if (!target)
        return nullptr;
    if (b.isValid())
        QMetaObject::invokeMethod(target, method, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, a), Q_ARG(QVariant, b));
    else
        QMetaObject::invokeMethod(target, method, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, a));
    return ret.value<QObject*>();
}

QVariantMap modelDataOf(QObject* row)
{
    return row ? row->property("modelData").toMap() : QVariantMap();
}

QQuickItem* popupBox(QObject* popup)
{
    return popup ? popup->property("background").value<QQuickItem*>() : nullptr;
}

QString dataUrl(QString const& title)
{
    return QStringLiteral("data:text/html;charset=utf-8,") + QString::fromUtf8(QUrl::toPercentEncoding(
        QStringLiteral("<title>%1</title><body style='background:#1a1b26;color:#c0caf5'><h1>%1</h1></body>").arg(title)));
}

struct Shooter {
    QQuickWindow* window { nullptr };
    QString dir;
    QStringList saved;

    // Saves the union of the given items' scene rects (plus a margin) from one window grab.
    void shot(QString const& name, QList<QQuickItem*> const& items, int margin = 14)
    {
        if (!window)
            return;
        QRectF rect;
        for (QQuickItem* it : items) {
            if (!it || !it->isVisible())
                continue;
            QRectF const r = it->mapRectToScene(QRectF(0, 0, it->width(), it->height()));
            rect = rect.isNull() ? r : rect.united(r);
        }
        QImage const img = window->grabWindow();
        if (img.isNull())
            return;
        qreal const dpr = img.devicePixelRatio() > 0 ? img.devicePixelRatio() : 1.0;
        QRect crop = rect.isNull() ? img.rect()
                                   : QRectF(rect.adjusted(-margin, -margin, margin, margin).topLeft() * dpr,
                                         rect.adjusted(-margin, -margin, margin, margin).size() * dpr)
                                         .toAlignedRect()
                                         .intersected(img.rect());
        QString const path = QDir(dir).filePath(name + QStringLiteral(".png"));
        if (img.copy(crop).save(path))
            saved.append(path);
    }
};

}

void runSleepUiVerify(QQmlApplicationEngine& engine)
{
    Checks c;
    QObject* rootObj = engine.rootObjects().isEmpty() ? nullptr : engine.rootObjects().first();
    auto* window = qobject_cast<QQuickWindow*>(rootObj);
    auto* tabs = rootObj ? rootObj->findChild<TabManager*>(QStringLiteral("tabManager")) : nullptr;
    auto* lifecycle = TabLifecycleManager::instance();
    auto* sampler = TabMemorySampler::instance();
    auto* config = RavelConfig::instance();
    if (!window || !tabs || !lifecycle || !sampler || !config) {
        c.step(QStringLiteral("bootstrap"), false, QStringLiteral("missing window, tab manager or lifecycle"));
        QCoreApplication::exit(1);
        return;
    }
    window->resize(1440, 980);
    config->setLifecyclePsiDiscard(false);
    config->flushPendingWrites();

    Shooter shooter;
    shooter.window = window;
    shooter.dir = qEnvironmentVariable("RAVEL_SLEEP_UI_SHOT_DIR", QStringLiteral("/tmp/ravel-verify-sleep-ui"));
    QDir().mkpath(shooter.dir);

    // ---- 0. Nothing is sampled while no card and no Performance page is on screen ----
    int const samplesAtStart = sampler->sampleCount();
    pumpMs(4500);
    c.step(QStringLiteral("0.no-sampling-while-hidden"), !sampler->active() && sampler->sampleCount() == samplesAtStart,
        QStringLiteral("samples %1 -> %2 over 4.5 s, active=%3").arg(samplesAtStart).arg(sampler->sampleCount()).arg(sampler->active()));

    // ---- 1. A scripted set of tabs ----
    QString const ws = tabs->activeWorkspaceId();
    int tabActive = tabs->activeTabId();
    if (tabActive < 0)
        tabActive = tabs->createTab(dataUrl(QStringLiteral("Active tab")), true, -1, true);
    int const tabToday = tabs->createTab(dataUrl(QStringLiteral("Gemini · Plan the RAV-48 rollout")), false, -1, true);
    int const tabPinned = tabs->createTab(dataUrl(QStringLiteral("TheAirick/ravel: Composed for Linux")), false, -1, true);
    tabs->setTabPinned(tabPinned, true);
    int const tabEssential = tabs->createTab(dataUrl(QStringLiteral("Inbox (3) - Mail")), false, -1, true);
    tabs->setTabEssential(tabEssential, true);
    QString const folder = tabs->createGroup(QStringLiteral("Reading"), false);
    int const tabInFolder = tabs->createTabInGroup(folder, dataUrl(QStringLiteral("Ladybird engine deep dive")), false);
    int const tabOwn = tabs->createTabInGroup(folder, dataUrl(QStringLiteral("cgroup memory.reclaim notes")), false);
    int const tabUnloaded = tabs->createTab(dataUrl(QStringLiteral("Amazon.com: USB-C hub")), false, -1, true);
    tabs->setGroupSleepLevel(folder, QStringLiteral("doze"));
    tabs->setTabSleepLevel(tabOwn, QStringLiteral("freeze"));
    tabs->activateTab(tabActive);
    pumpUntil([&]() { return tabs->webViewForTab(tabToday) != nullptr; }, 4000);
    pumpMs(1500);
    tabs->unloadTab(tabUnloaded);
    pumpMs(300);
    c.step(QStringLiteral("1.scripted-tabs"), tabToday >= 0 && tabPinned >= 0 && tabEssential >= 0 && !folder.isEmpty() && tabOwn >= 0,
        QStringLiteral("workspace %1").arg(ws));

    auto* sidebarList = rootObj->findChild<QQuickItem*>(QStringLiteral("sidebarList"));
    auto* tabMenu = rootObj->findChild<QObject*>(QStringLiteral("tabContextMenu"));
    auto* groupMenu = rootObj->findChild<QObject*>(QStringLiteral("groupContextMenu"));
    auto* todayMenu = rootObj->findChild<QObject*>(QStringLiteral("todayMenu"));
    auto* essGrid = rootObj->findChild<QQuickItem*>(QStringLiteral("essentialsGrid"));
    auto* essMenu = rootObj->findChild<QObject*>(QStringLiteral("essentialTileContextMenu"));
    auto* hoverCard = rootObj->findChild<QObject*>(QStringLiteral("tabHoverPopover"));
    if (!sidebarList || !tabMenu || !groupMenu || !todayMenu || !essGrid || !essMenu || !hoverCard) {
        c.step(QStringLiteral("1b.ui-objects"), false, QStringLiteral("sidebarList=%1 tabMenu=%2 groupMenu=%3 today=%4 ess=%5/%6 hover=%7")
            .arg(sidebarList != nullptr).arg(tabMenu != nullptr).arg(groupMenu != nullptr).arg(todayMenu != nullptr)
            .arg(essGrid != nullptr).arg(essMenu != nullptr).arg(hoverCard != nullptr));
        QCoreApplication::exit(1);
        return;
    }
    auto rowItemForTab = [&](int tid) -> QQuickItem* {
        return qobject_cast<QQuickItem*>(callObj(sidebarList, "rowItemForTab", tid));
    };
    auto closeMenu = [&](QObject* menu) {
        QMetaObject::invokeMethod(menu, "close");
        pumpUntil([&]() { return !menu->property("visible").toBool(); }, 800);
        pumpMs(80);
    };
    auto openSubmenu = [&](QObject* menu, QString const& rowId) -> QObject* {
        QObject* row = callObj(menu, "findRowById", rowId);
        if (!row)
            return nullptr;
        QVariant anchor = row->property("anchorRow");
        QMetaObject::invokeMethod(menu, "openSubmenuForRow", Q_ARG(QVariant, row->property("modelData")),
            Q_ARG(QVariant, anchor.isValid() ? anchor : QVariant::fromValue(row)));
        pumpUntil([&]() { return menu->property("hasOpenSubmenu").toBool(); }, 800);
        pumpMs(250); // let the entrance finish before a screenshot
        return row;
    };
    auto sub = [&](QObject* menu, QString const& id) { return callObj(menu, "findSubmenuRowById", id); };
    auto isChecked = [](QObject* row) { return row && row->property("isChecked").toBool(); };
    auto isInherited = [](QObject* row) { return row && row->property("isInherited").toBool(); };
    auto submenuHas = [&](QObject* menu, std::function<bool(QVariantMap const&)> const& pred) {
        auto* popup = menu->property("submenuPopupItem").value<QObject*>();
        QVariantList const items = popup ? popup->property("submenuItems").toList() : QVariantList();
        for (QVariant const& v : items) {
            if (pred(v.toMap()))
                return true;
        }
        return false;
    };
    auto menuBoxes = [&](QObject* menu) {
        QList<QQuickItem*> boxes { popupBox(menu) };
        if (menu->property("hasOpenSubmenu").toBool())
            boxes.append(popupBox(menu->property("submenuPopupItem").value<QObject*>()));
        return boxes;
    };

    // ---- 2. Tab menu: a Today tab with no level of its own ----
    {
        QString const p = QStringLiteral("sleep|tab|%1|").arg(tabToday);
        QQuickItem* anchor = rowItemForTab(tabToday);
        QMetaObject::invokeMethod(sidebarList, "openTabContextMenu", Q_ARG(QVariant, tabToday), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
            Q_ARG(QVariant, 40.0), Q_ARG(QVariant, 16.0), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(anchor ? anchor : sidebarList))));
        pumpUntil([&]() { return tabMenu->property("visible").toBool(); }, 800);
        QObject* parent = openSubmenu(tabMenu, QStringLiteral("sleep-menu-tab"));
        QVariantMap const pm = modelDataOf(parent);
        bool const noPauseRows = !callObj(tabMenu, "findRowById", QStringLiteral("freeze")) && !callObj(tabMenu, "findRowById", QStringLiteral("thaw"));
        QObject* def = sub(tabMenu, p + QStringLiteral("default"));
        QObject* unloadRow = sub(tabMenu, p + QStringLiteral("row-unload"));
        QObject* freezeRow = sub(tabMenu, p + QStringLiteral("level|freeze"));
        QObject* chip15 = nullptr;
        for (QObject* popup : { tabMenu, tabMenu->property("submenuPopupItem").value<QObject*>() }) {
            auto* content = popup ? popup->property("contentItem").value<QQuickItem*>() : nullptr;
            if (QQuickItem* found = findItem(content, QStringLiteral("menuChip_") + p + QStringLiteral("unload|15m")))
                chip15 = found;
        }
        {
            auto* overlay = tabMenu->property("_overlayParent").value<QQuickItem*>();
            QQuickItem* box = popupBox(tabMenu);
            std::cout << "INFO tab menu: height " << tabMenu->property("height").toDouble() << " y " << tabMenu->property("y").toDouble()
                      << " box " << (box ? box->height() : -1) << " overlay " << (overlay ? overlay->height() : -1) << " window " << window->height()
                      << " items " << tabMenu->property("menuItems").toList().size() << "\n";
        }
        QString const hint = modelDataOf(def).value(QStringLiteral("shortcut")).toString();
        // Rows must know their menu (heights, checks and clicks all go through it), and the card
        // must be tall enough for every row, so nothing at the bottom is cut off.
        bool const rowsBound = parent && parent->property("menuCard").value<QObject*>() == tabMenu;
        QQuickItem* const tabMenuBox = popupBox(tabMenu);
        auto* const tabMenuScroll = tabMenu->property("contentItem").value<QQuickItem*>();
        bool const fits = tabMenuScroll && tabMenuScroll->property("contentHeight").toDouble() <= tabMenuScroll->height() + 0.5
            && tabMenuBox && tabMenuBox->height() > 200;
        c.step(QStringLiteral("2a.menu-rows-bound-and-fit"), rowsBound && fits,
            QStringLiteral("rowsBound=%1 content %2 in %3").arg(rowsBound)
                .arg(tabMenuScroll ? tabMenuScroll->property("contentHeight").toDouble() : -1)
                .arg(tabMenuScroll ? tabMenuScroll->height() : -1));
        bool const ok = parent && pm.value(QStringLiteral("label")).toString() == QStringLiteral("Sleep")
            && pm.value(QStringLiteral("detail")).toString() == QStringLiteral("Unload 15m")
            && isChecked(def) && !isChecked(unloadRow) && isInherited(unloadRow) && !isChecked(freezeRow) && !isInherited(freezeRow)
            && hint == QStringLiteral("Unload 15m · Today") && noPauseRows
            && chip15 && chip15->property("inherited").toBool()
            && submenuHas(tabMenu, [&](QVariantMap const& m) { return m.value(QStringLiteral("id")).toString() == p + QStringLiteral("now")
                                                                    && m.value(QStringLiteral("label")).toString() == QStringLiteral("Sleep now"); });
        c.step(QStringLiteral("2.tab-menu-inherits-today"), ok,
            QStringLiteral("detail='%1' default=%2 hint='%3' unloadInherited=%4 chip15Inherited=%5 noPause=%6")
                .arg(pm.value(QStringLiteral("detail")).toString()).arg(isChecked(def)).arg(hint).arg(isInherited(unloadRow))
                .arg(chip15 ? chip15->property("inherited").toBool() : false).arg(noPauseRows));
        shooter.shot(QStringLiteral("tab-menu"), menuBoxes(tabMenu));

        // Picking Freeze sets the tab's own level.
        if (freezeRow)
            QMetaObject::invokeMethod(tabMenu, "triggerRow", Q_ARG(QVariant, freezeRow->property("modelData")),
                Q_ARG(QVariant, QVariant::fromValue(freezeRow)), Q_ARG(QVariant, true));
        bool const set = pumpUntil([&]() { return tabs->tabSleepLevel(tabToday) == QStringLiteral("freeze"); }, 1200);
        pumpUntil([&]() { return !tabMenu->property("visible").toBool(); }, 1200);
        c.step(QStringLiteral("2b.tab-menu-sets-level"), set, tabs->tabSleepLevel(tabToday));
        closeMenu(tabMenu);
        tabs->setTabSleepLevel(tabToday, QString());
    }

    // ---- 3. Tab menu: a tab with its own level inside a Doze folder ----
    {
        QString const p = QStringLiteral("sleep|tab|%1|").arg(tabOwn);
        QMetaObject::invokeMethod(sidebarList, "openTabContextMenu", Q_ARG(QVariant, tabOwn), Q_ARG(QVariant, false), Q_ARG(QVariant, QString()),
            Q_ARG(QVariant, 40.0), Q_ARG(QVariant, 16.0), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
        pumpUntil([&]() { return tabMenu->property("visible").toBool(); }, 800);
        QObject* parent = openSubmenu(tabMenu, QStringLiteral("sleep-menu-tab"));
        QObject* def = sub(tabMenu, p + QStringLiteral("default"));
        QObject* freeze = sub(tabMenu, p + QStringLiteral("level|freeze"));
        QObject* doze = sub(tabMenu, p + QStringLiteral("level|doze"));
        QString const hint = modelDataOf(def).value(QStringLiteral("shortcut")).toString();
        bool const ok = parent && modelDataOf(parent).value(QStringLiteral("detail")).toString() == QStringLiteral("Freeze")
            && !isChecked(def) && isChecked(freeze) && !isInherited(doze) && hint == QStringLiteral("Doze · Reading folder");
        c.step(QStringLiteral("3.tab-menu-own-level-checked"), ok,
            QStringLiteral("freezeChecked=%1 defaultChecked=%2 hint='%3'").arg(isChecked(freeze)).arg(isChecked(def)).arg(hint));
        closeMenu(tabMenu);
    }

    // ---- 4. Folder menu ----
    {
        QString const p = QStringLiteral("sleep|group|%1|").arg(folder);
        QMetaObject::invokeMethod(sidebarList, "openGroupContextMenu", Q_ARG(QVariant, folder), Q_ARG(QVariant, 40.0), Q_ARG(QVariant, 16.0),
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
        pumpUntil([&]() { return groupMenu->property("visible").toBool(); }, 800);
        QObject* parent = openSubmenu(groupMenu, QStringLiteral("sleep-menu-group"));
        QObject* doze = sub(groupMenu, p + QStringLiteral("level|doze"));
        QObject* def = sub(groupMenu, p + QStringLiteral("default"));
        bool const caption = submenuHas(groupMenu, [](QVariantMap const& m) {
            return m.value(QStringLiteral("caption")).toString() == QStringLiteral("1 tab has its own level");
        });
        bool const sleepNow = submenuHas(groupMenu, [&](QVariantMap const& m) {
            return m.value(QStringLiteral("id")).toString() == p + QStringLiteral("now")
                && m.value(QStringLiteral("label")).toString().startsWith(QStringLiteral("Sleep "));
        });
        QString const hint = modelDataOf(def).value(QStringLiteral("shortcut")).toString();
        bool const ok = parent && modelDataOf(parent).value(QStringLiteral("detail")).toString() == QStringLiteral("Doze")
            && isChecked(doze) && !isChecked(def) && caption && sleepNow && hint.endsWith(QStringLiteral(" · Pinned"));
        c.step(QStringLiteral("4.folder-menu"), ok,
            QStringLiteral("dozeChecked=%1 caption=%2 sleepNow=%3 hint='%4'").arg(isChecked(doze)).arg(caption).arg(sleepNow).arg(hint));
        shooter.shot(QStringLiteral("folder-menu"), menuBoxes(groupMenu));
        closeMenu(groupMenu);
    }

    // ---- 5. Essentials menu: this Essential and all Essentials ----
    {
        QMetaObject::invokeMethod(essGrid, "openTileContextMenu", Q_ARG(QVariant, tabEssential), Q_ARG(QVariant, QString()), Q_ARG(QVariant, false),
            Q_ARG(QVariant, 20.0), Q_ARG(QVariant, 20.0), Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(essGrid))));
        pumpUntil([&]() { return essMenu->property("visible").toBool(); }, 800);
        QObject* thisRow = callObj(essMenu, "findRowById", QStringLiteral("sleep-menu-tab"));
        QObject* allRow = openSubmenu(essMenu, QStringLiteral("sleep-menu-essentials"));
        QString const p = QStringLiteral("sleep|kind|essentials|");
        QObject* def = sub(essMenu, p + QStringLiteral("default"));
        bool const header = submenuHas(essMenu, [](QVariantMap const& m) { return m.value(QStringLiteral("header")).toString() == QStringLiteral("All Essentials"); });
        bool const sleepNow = submenuHas(essMenu, [&](QVariantMap const& m) {
            return m.value(QStringLiteral("label")).toString() == QStringLiteral("Sleep hidden Essentials now");
        });
        QString const hint = modelDataOf(def).value(QStringLiteral("shortcut")).toString();
        bool const ok = thisRow && allRow && modelDataOf(allRow).value(QStringLiteral("label")).toString() == QStringLiteral("Sleep: all Essentials")
            && header && sleepNow && isChecked(def) && hint.endsWith(QStringLiteral(" · Ravel default"));
        c.step(QStringLiteral("5.essentials-menu"), ok,
            QStringLiteral("this=%1 all='%2' header=%3 hint='%4' sleepNow=%5").arg(thisRow != nullptr)
                .arg(modelDataOf(allRow).value(QStringLiteral("label")).toString()).arg(header).arg(hint).arg(sleepNow));
        shooter.shot(QStringLiteral("essentials-menu"), menuBoxes(essMenu));
        closeMenu(essMenu);
    }

    // ---- 6. Today menu ----
    {
        QMetaObject::invokeMethod(sidebarList, "openTodayMenu", Q_ARG(QVariant, 20.0), Q_ARG(QVariant, 40.0),
            Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(sidebarList))));
        pumpUntil([&]() { return todayMenu->property("visible").toBool(); }, 800);
        QObject* row = callObj(todayMenu, "findRowById", QStringLiteral("sleep-menu-today"));
        QVariantMap const m = modelDataOf(row);
        c.step(QStringLiteral("6.today-menu"), row && m.value(QStringLiteral("label")).toString() == QStringLiteral("Sleep: Today tabs")
                && m.value(QStringLiteral("detail")).toString() == QStringLiteral("Unload 15m"),
            QStringLiteral("'%1' '%2'").arg(m.value(QStringLiteral("label")).toString(), m.value(QStringLiteral("detail")).toString()));
        closeMenu(todayMenu);
    }

    // ---- 7. The hover meter in every state ----
    QList<QQuickItem*> hoverBoxes;
    auto openHover = [&](int tid) -> bool {
        QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
        pumpMs(60);
        QQuickItem* row = rowItemForTab(tid);
        if (!row)
            return false;
        QMetaObject::invokeMethod(hoverCard, "openForRow", Q_ARG(QVariant, QVariant::fromValue(row)));
        bool const open = pumpUntil([&]() { return hoverCard->property("visible").toBool() && hoverCard->property("tabId").toInt() == tid; }, 1000);
        pumpMs(350); // entrance + meter fade
        return open;
    };
    auto meterLeft = [&]() { return hoverCard->property("meterLeftText").toString(); };
    auto meterRight = [&]() { return hoverCard->property("meterRightText").toString(); };
    auto meterItem = [&]() -> QList<QQuickItem*> {
        auto* content = hoverCard->property("contentItem").value<QQuickItem*>();
        return { popupBox(hoverCard), content };
    };
    struct MeterCase {
        QString name;
        int tabId;
        LifecycleState state;
        QRegularExpression left;
        QRegularExpression right;
    };
    QRegularExpression const mb(QStringLiteral("^(\\d+ MB|\\d+\\.\\d GB) · "));
    std::vector<MeterCase> const cases {
        { QStringLiteral("awake-visible"), tabActive, LifecycleState::Active,
            QRegularExpression(QStringLiteral("^((\\d+ MB|\\d+\\.\\d GB) · )?Awake( · \\d+% CPU)?$")), QRegularExpression(QStringLiteral("^Unload after 15 min$")) },
        { QStringLiteral("awake-grace"), tabToday, LifecycleState::Awake,
            QRegularExpression(QStringLiteral("^((\\d+ MB|\\d+\\.\\d GB) · )?Awake( · \\d+% CPU)?$")), QRegularExpression(lifecycle->freezer().isAvailable() ? QStringLiteral("^(Freezes in \\d+ min|Freezes soon|Kept awake: .+)$")
                                                                 : QStringLiteral("^(Unloads in \\d+ min|Kept awake: .+)$")) },
        { QStringLiteral("dozing"), tabInFolder, LifecycleState::Dozing,
            QRegularExpression(QStringLiteral("^((\\d+ MB|\\d+\\.\\d GB) · )?Dozing( · \\d+% CPU)?$")), QRegularExpression(QStringLiteral("^Never unloads$")) },
        { QStringLiteral("frozen-will-unload"), tabPinned, LifecycleState::Frozen,
            QRegularExpression(QStringLiteral("^((\\d+ MB|\\d+\\.\\d GB) · )?Frozen$")), QRegularExpression(QStringLiteral("^Unloads in (\\d+ min|\\d+ h \\d+ m|\\d+ h)$")) },
        { QStringLiteral("frozen-never-unloads"), tabOwn, LifecycleState::Frozen,
            QRegularExpression(QStringLiteral("^((\\d+ MB|\\d+\\.\\d GB) · )?Frozen$")), QRegularExpression(QStringLiteral("^Never unloads$")) },
        { QStringLiteral("unloaded"), tabUnloaded, LifecycleState::Discarded,
            QRegularExpression(QStringLiteral("^0 MB · Unloaded$")), QRegularExpression(QStringLiteral("^(|Your spot is saved|Resumes at .+)$")) },
    };
    bool numbersSeen = false;
    for (MeterCase const& mc : cases) {
        if (mc.state == LifecycleState::Dozing || mc.state == LifecycleState::Frozen)
            tabs->setTabLifecycleState(mc.tabId, mc.state);
        bool const open = openHover(mc.tabId);
        if (mc.state != LifecycleState::Discarded)
            pumpUntil([&]() { return mb.match(meterLeft()).hasMatch(); }, 3000);
        numbersSeen = numbersSeen || (mc.state != LifecycleState::Discarded && mb.match(meterLeft()).hasMatch());
        QString const left = meterLeft();
        QString const right = meterRight();
        std::cout << "INFO meter " << mc.name.toStdString() << ": card visible " << hoverCard->property("visible").toBool()
                  << " viewers [" << sampler->viewers().join(QLatin1Char(',')).toStdString() << "]" << " active " << sampler->active()
                  << " samples " << sampler->sampleCount() << " inFlight " << sampler->sampleInFlight()
                  << " known " << sampler->tabMemory(mc.tabId).value(QStringLiteral("known")).toBool()
                  << " viewPids " << lifecycle->freezer().allViewPids().size() << " tabPids " << lifecycle->freezer().allViewPids().value(mc.tabId).size() << "\n";
        auto* leftItem = findItem(hoverCard->property("contentItem").value<QQuickItem*>(), QStringLiteral("tabHoverMeterLeft"));
        bool const shown = leftItem && leftItem->property("text").toString() == left;
        c.step(QStringLiteral("7.meter-%1").arg(mc.name),
            open && mc.left.match(left).hasMatch() && mc.right.match(right).hasMatch() && shown,
            QStringLiteral("'%1' | '%2'").arg(left, right));
        shooter.shot(QStringLiteral("hover-meter-%1").arg(mc.name), meterItem(), 18);
    }
    c.step(QStringLiteral("7b.meter-height-123"), qAbs(hoverCard->property("height").toDouble() - 123.0) < 0.5,
        QString::number(hoverCard->property("height").toDouble()));
    c.step(QStringLiteral("7c.no-paused-pill"), !hoverCard->property("subtitleSummary").toString().contains(QStringLiteral("Paused"))
            && !hoverCard->property("subtitleSummary").toString().contains(QStringLiteral("Unloaded")),
        hoverCard->property("subtitleSummary").toString());
    c.step(QStringLiteral("7d.memory-numbers"), numbersSeen || !lifecycle->freezeAvailable(),
        numbersSeen ? QStringLiteral("sampled numbers shown") : QStringLiteral("no renderer pids tracked here (freezer off); state words only"));

    // ---- 8. GUI-thread cost per frame while the card is open (polish + sync) ----
    {
        std::vector<double> frames;
        QElapsedTimer frameTimer;
        bool inFrame = false;
        auto c1 = QObject::connect(window, &QQuickWindow::afterAnimating, window, [&]() {
            frameTimer.start();
            inFrame = true;
        }, Qt::DirectConnection);
        auto c2 = QObject::connect(window, &QQuickWindow::afterSynchronizing, window, [&]() {
            if (inFrame)
                frames.push_back(static_cast<double>(frameTimer.nsecsElapsed()) / 1e6);
            inFrame = false;
        }, Qt::DirectConnection);
        auto measure = [&](int ms, std::function<void(int)> const& perTick) {
            frames.clear();
            QElapsedTimer t;
            t.start();
            int tick = 0;
            while (t.elapsed() < ms) {
                perTick(tick++);
                window->update();
                QCoreApplication::processEvents(QEventLoop::AllEvents, 16);
                QThread::msleep(8);
            }
            std::vector<double> sorted = frames;
            std::sort(sorted.begin(), sorted.end());
            double const p95 = sorted.empty() ? 0.0 : sorted[std::min(sorted.size() - 1, static_cast<size_t>(sorted.size() * 0.95))];
            double const med = sorted.empty() ? 0.0 : sorted[sorted.size() / 2];
            return std::make_tuple(p95, med, static_cast<int>(sorted.size()));
        };
        // Two checks, kept apart so a slow or busy machine can't hide a real fault:
        //   8   correctness: frames keep coming while the card is open (more than 20 in 3 s);
        //   8b  timing only: the open card adds under 2 ms (p95) of GUI-thread work per frame.
        //       Best of up to three measurements, as other work on a shared builder can stall
        //       any single one.
        struct Run {
            double closedP95 { 0 }, closedMed { 0 }, openP95 { 0 }, openMed { 0 };
            int closedN { 0 }, openN { 0 };
            double added() const { return openP95 - closedP95; }
        };
        auto runOnce = [&]() {
            Run r;
            QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
            pumpMs(200);
            std::tie(r.closedP95, r.closedMed, r.closedN) = measure(1500, [](int) {});
            openHover(tabOwn);
            std::tie(r.openP95, r.openMed, r.openN) = measure(3000, [&](int tick) {
                // Make the meter work: state swaps (cross-fade + glyph pop) and fresh samples.
                if (tick % 40 == 0)
                    tabs->setTabLifecycleState(tabOwn, (tick / 40) % 2 ? LifecycleState::Frozen : LifecycleState::Dozing);
                if (tick % 25 == 0)
                    sampler->requestSample();
            });
            return r;
        };
        auto describe = [](Run const& r) {
            return QStringLiteral("p95 open %1 ms (median %2, %3 frames) vs closed %4 ms (median %5, %6 frames): card adds %7 ms")
                .arg(r.openP95, 0, 'f', 3).arg(r.openMed, 0, 'f', 3).arg(r.openN).arg(r.closedP95, 0, 'f', 3).arg(r.closedMed, 0, 'f', 3).arg(r.closedN)
                .arg(r.added(), 0, 'f', 3);
        };
        Run const first = runOnce();
        c.step(QStringLiteral("8.hover-card-frames-while-open"), first.openN > 20, describe(first));
        Run best = first;
        QStringList tries { QString::number(first.added(), 'f', 3) };
        for (int attempt = 1; attempt < 3 && best.added() >= 2.0 && first.openN > 20; ++attempt) {
            Run const again = runOnce();
            tries.append(QString::number(again.added(), 'f', 3));
            if (again.openN > 20 && again.added() < best.added())
                best = again;
        }
        QObject::disconnect(c1);
        QObject::disconnect(c2);
        tabs->setTabLifecycleState(tabOwn, LifecycleState::Frozen);
        c.step(QStringLiteral("8b.timing-hover-card-gui-thread-under-2ms"), best.openN > 20 && best.added() < 2.0,
            QStringLiteral("best of [%1] ms: %2").arg(tries.join(QStringLiteral(", ")), describe(best)));
    }

    // ---- 9. Sampling follows the card ----
    {
        bool const activeOpen = sampler->active();
        QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
        bool const closed = pumpUntil([&]() { return !hoverCard->property("visible").toBool(); }, 800);
        pumpMs(100);
        std::cout << "INFO after dismiss: closed " << closed << " visible " << hoverCard->property("visible").toBool()
                  << " opened " << hoverCard->property("opened").toBool() << " state " << hoverCard->property("stateName").toString().toStdString()
                  << " viewers [" << sampler->viewers().join(QLatin1Char(',')).toStdString() << "]\n";
        int const before = sampler->sampleCount();
        pumpMs(4500);
        // A sample already running when the card closed may still land; nothing new starts.
        c.step(QStringLiteral("9.sampling-stops-with-card"), closed && activeOpen && !sampler->active() && sampler->sampleCount() <= before + 1,
            QStringLiteral("activeWhileOpen=%1 samples after close %2 -> %3").arg(activeOpen).arg(before).arg(sampler->sampleCount()));
    }

    // ---- 10. Settings → Performance ----
    {
        int const settingsTab = tabs->openSettings(QStringLiteral("performance"));
        QQuickItem* page = nullptr;
        QQuickItem* perf = nullptr;
        pumpUntil([&]() {
            page = findItem(window->contentItem(), QStringLiteral("settingsPage_%1").arg(settingsTab));
            perf = page ? findItem(page, QStringLiteral("settingsCategory_performance")) : nullptr;
            return perf && perf->isVisible();
        }, 3000);
        bool const sampling = pumpUntil([&]() { return sampler->active() && sampler->sampleCount() > 0; }, 3000);
        pumpMs(2600); // a refresh or two
        auto* table = perf ? findItem(perf, QStringLiteral("settingsPerformanceTable")) : nullptr;
        double const rowsBytes = table ? table->property("rowsBytes").toDouble() : -1;
        double const totalBytes = table ? table->property("totalBytes").toDouble() : -2;
        int const tabRows = table ? table->property("tabRowCount").toInt() : 0;
        QList<QQuickItem*> rows;
        findItemsWithPrefix(perf, QStringLiteral("settingsPerformanceRow_"), rows);
        double visibleSum = 0;
        double visibleTotal = -1;
        for (QQuickItem* r : rows) {
            QString const n = r->objectName();
            if (n == QStringLiteral("settingsPerformanceRow_total"))
                visibleTotal = r->property("bytes").toDouble();
            else
                visibleSum += r->property("bytes").toDouble();
        }
        c.step(QStringLiteral("10.performance-rows-add-up"), perf && sampling && rowsBytes >= 0 && qAbs(rowsBytes - totalBytes) < 1.0
                && qAbs(visibleSum - visibleTotal) < 1.0 && tabRows >= 6,
            QStringLiteral("rows %1 B, total %2 B, delegates %3 vs %4, %5 tab rows, sampling %6 (active %7, samples %8)")
                .arg(qint64(rowsBytes)).arg(qint64(totalBytes)).arg(qint64(visibleSum)).arg(qint64(visibleTotal)).arg(tabRows)
                .arg(sampling).arg(sampler->active()).arg(sampler->sampleCount()));
        auto* stat = perf ? findItem(perf, QStringLiteral("settingsPerformanceStat_sleeping")) : nullptr;
        c.step(QStringLiteral("10b.performance-overview"), stat && stat->property("valueText").toString().contains(QStringLiteral(" of ")),
            stat ? stat->property("valueText").toString() : QStringLiteral("missing"));
        auto* budgetRow = perf ? findItem(perf, QStringLiteral("settingsRow_lifecycle_memory_budget")) : nullptr;
        bool const defaultsOk = perf && findItem(perf, QStringLiteral("settingsRow_lifecycle_essentials"))
            && findItem(perf, QStringLiteral("settingsRow_lifecycle_pinned")) && findItem(perf, QStringLiteral("settingsRow_lifecycle_today"))
            && budgetRow && findItem(budgetRow, QStringLiteral("settingsInfoButton_lifecycle_memory_budget"))
            && !findItem(perf, QStringLiteral("settingsRow_lifecycle_exempt_pinned"));
        c.step(QStringLiteral("10c.defaults-card-replaces-old-toggle"), defaultsOk);

        // 10e. Two Performance pages at once (a Settings tab in another window, or Peek): each
        // registers under its own viewer name, so hiding or closing one keeps the other sampling.
        {
            QStringList const viewersBefore = sampler->viewers();
            QQmlComponent comp(&engine);
            comp.loadFromModule(QStringLiteral("Ravel.Shell"), QStringLiteral("SettingsPerformance"));
            auto* second = qobject_cast<QQuickItem*>(comp.create());
            bool const created = second != nullptr;
            if (second) {
                second->setParentItem(window->contentItem());
                second->setWidth(600);
                second->setVisible(true);
            }
            pumpMs(150);
            QStringList const viewersBoth = sampler->viewers();
            if (second)
                second->setVisible(false);
            pumpMs(150);
            bool const stillAfterHide = sampler->active() && sampler->viewers() == viewersBefore;
            delete second;
            second = nullptr;
            pumpMs(150);
            int const samplesNow = sampler->sampleCount();
            bool const stillSampling = pumpUntil([&]() { return sampler->sampleCount() > samplesNow; }, 3500);
            bool const ok = created && viewersBefore.size() == 1 && viewersBoth.size() == 2
                && stillAfterHide && sampler->viewers() == viewersBefore && stillSampling;
            c.step(QStringLiteral("10e.two-performance-pages-keep-own-viewers"), ok,
                QStringLiteral("before [%1], both [%2], after [%3], still sampling %4%5")
                    .arg(viewersBefore.join(QLatin1Char(',')), viewersBoth.join(QLatin1Char(',')),
                        sampler->viewers().join(QLatin1Char(',')))
                    .arg(stillSampling)
                    .arg(comp.isError() ? QStringLiteral(" (") + comp.errorString().trimmed() + QStringLiteral(")") : QString()));
        }
        if (page) {
            window->resize(1440, 2300);
            pumpMs(400);
            auto* flick = findItem(page, QStringLiteral("settingsContentFlick"));
            Q_UNUSED(flick);
            shooter.shot(QStringLiteral("settings-performance"), { page }, 0);
            window->resize(1440, 980);
            pumpMs(200);
        }
        tabs->activateTab(tabActive);
        pumpMs(300);
        bool const stopped = pumpUntil([&]() { return !sampler->active(); }, 1500);
        c.step(QStringLiteral("10d.sampling-stops-when-page-hidden"), stopped,
            QStringLiteral("viewers [%1], page visible %2").arg(sampler->viewers().join(QLatin1Char(',')))
                .arg(perf ? perf->isVisible() : false));
    }

    // ---- 11. A rules.toml sleep rule reaches tabSleepInfo (menus, Performance) and the hover meter ----
    {
        auto* rules = RulesManager::instance();
        QString const path = rules->mainFilePath();
        QDir().mkpath(QFileInfo(path).absolutePath());
        QByteArray const text = "version = 1\n\n[[rule]]\nname = \"Verify notes stay awake\"\n"
                                "url = \"data:*RulesVerifyNotes*\"\nsleep = \"always-awake\"\n";
        {
            QFile f(path + QStringLiteral(".tmp~"));
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
                f.write(text);
        }
        QFile::remove(path);
        QFile::rename(path + QStringLiteral(".tmp~"), path);
        int const tabRule = tabs->createTab(dataUrl(QStringLiteral("RulesVerifyNotes")), false, -1, true);
        tabs->activateTab(tabActive);
        rules->reloadNow();
        bool const loaded = pumpUntil([&]() { return rules->ruleCount() == 1 && !rules->parsePending(); }, 3000);
        QString const want = QStringLiteral("rule \"Verify notes stay awake\" (rules.toml:3)");
        QVariantMap const info = lifecycle->tabSleepInfo(tabRule);
        bool const infoOk = info.value(QStringLiteral("level")).toString() == QStringLiteral("always-awake")
            && info.value(QStringLiteral("sourceLabel")).toString() == want
            && info.value(QStringLiteral("defaultSourceLabel")).toString() == want;
        c.step(QStringLiteral("11.rules-toml-in-tab-sleep-info"), loaded && infoOk,
            QStringLiteral("rules=%1 level=%2 source='%3' default='%4'")
                .arg(rules->ruleCount())
                .arg(info.value(QStringLiteral("level")).toString(), info.value(QStringLiteral("sourceLabel")).toString(),
                    info.value(QStringLiteral("defaultSourceLabel")).toString()));
        bool const open = openHover(tabRule);
        pumpUntil([&]() { return meterRight() == QStringLiteral("Never sleeps"); }, 2000);
        c.step(QStringLiteral("11b.rules-toml-in-hover-meter"), open && meterRight() == QStringLiteral("Never sleeps"),
            QStringLiteral("'%1' | '%2'").arg(meterLeft(), meterRight()));
        shooter.shot(QStringLiteral("hover-meter-rule"), meterItem(), 18);

        // Saving the file while the card is open renames the rule on the card at once (not on its
        // 15 s refresh).
        auto cardSource = [&]() {
            QVariant v = hoverCard->property("meterInfo");
            if (v.metaType() == QMetaType::fromType<QJSValue>())
                v = v.value<QJSValue>().toVariant();
            return v.toMap().value(QStringLiteral("sourceLabel")).toString();
        };
        QByteArray renamed = text;
        renamed.replace("Verify notes stay awake", "Renamed verify rule");
        {
            QFile f(path + QStringLiteral(".tmp~"));
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
                f.write(renamed);
        }
        QFile::remove(path);
        QFile::rename(path + QStringLiteral(".tmp~"), path);
        QString const wantRenamed = QStringLiteral("rule \"Renamed verify rule\" (rules.toml:3)");
        QElapsedTimer renameTimer;
        renameTimer.start();
        bool const renamedShown = pumpUntil([&]() { return cardSource() == wantRenamed; }, 2000);
        c.step(QStringLiteral("11c.open-hover-card-follows-a-rules-save"), renamedShown && hoverCard->property("visible").toBool(),
            QStringLiteral("'%1' after %2 ms").arg(cardSource()).arg(renameTimer.elapsed()));
        QMetaObject::invokeMethod(hoverCard, "dismiss", Q_ARG(bool, true));
        QFile::remove(path);
        rules->reloadNow();
        pumpUntil([&]() { return rules->ruleCount() == 0 && !rules->parsePending(); }, 3000);
        tabs->closeTab(tabRule);
        pumpMs(100);
    }

    // Leave the scripted states the way the engine expects them before shutdown.
    for (int tid : { tabInFolder, tabPinned, tabOwn })
        tabs->setTabLifecycleState(tid, LifecycleState::Awake);

    std::cout << "screenshots: " << shooter.saved.join(QStringLiteral(", ")).toStdString() << "\n";
    if (c.failures == 0)
        std::cout << "ravel-shell: verify-sleep-ui OK (all steps passed)\n" << std::flush;
    else
        std::cerr << "ravel-shell: verify-sleep-ui FAILED (" << c.failures << " step(s))\n" << std::flush;
    QCoreApplication::exit(c.failures == 0 ? 0 : 1);
}

}
