#include "model/EssentialsModel.h"

#include "config/RavelConfig.h"

#include <QHash>

namespace Ravel {

EssentialsModel::EssentialsModel(QObject* parent)
    : QAbstractListModel(parent)
{
    m_configConn = QObject::connect(
        RavelConfig::instance(),
        &RavelConfig::configChanged,
        this,
        &EssentialsModel::rebuildSlots);
}

int EssentialsModel::rowCount(QModelIndex const& parent) const
{
    if (parent.isValid())
        return 0;
    return static_cast<int>(m_slots.size());
}

QVariant EssentialsModel::data(QModelIndex const& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_slots.size())
        return {};

    EssentialSlotRow const& slot = m_slots.at(index.row());
    switch (role) {
    case SlotIdRole:
        return slot.slotId;
    case IsStackRole:
        return slot.isStack;
    case StackIdRole:
        return slot.stackId;
    case StackNameRole:
        return slot.stackName;
    case TabIdRole:
        return slot.tabId;
    case TitleRole:
        return slot.title;
    case UrlRole:
        return slot.url;
    case MemberCountRole:
        return slot.memberCount;
    case FaviconsRole:
        return slot.favicons;
    case ActiveFaviconRole:
        return slot.activeFavicon;
    case IsActiveRole:
        return slot.isActive;
    case HasLoadedMemberRole:
        return slot.hasLoadedMember;
    case PaletteModeRole:
        return slot.paletteMode;
    case FillARole:
        return slot.fillA;
    case FillBRole:
        return slot.fillB;
    case RingARole:
        return slot.ringA;
    case RingBRole:
        return slot.ringB;
    case RingTLRole:
        return slot.ringTL;
    case RingTRRole:
        return slot.ringTR;
    case RingBRRole:
        return slot.ringBR;
    case RingBLRole:
        return slot.ringBL;
    case LightSilhouetteRole:
        return slot.lightSilhouette;
    default:
        return {};
    }
}

QHash<int, QByteArray> EssentialsModel::roleNames() const
{
    return {
        { SlotIdRole, QByteArrayLiteral("slotId") },
        { IsStackRole, QByteArrayLiteral("isStack") },
        { StackIdRole, QByteArrayLiteral("stackId") },
        { StackNameRole, QByteArrayLiteral("stackName") },
        { TabIdRole, QByteArrayLiteral("tabId") },
        { TitleRole, QByteArrayLiteral("title") },
        { UrlRole, QByteArrayLiteral("url") },
        { MemberCountRole, QByteArrayLiteral("memberCount") },
        { FaviconsRole, QByteArrayLiteral("favicons") },
        { ActiveFaviconRole, QByteArrayLiteral("activeFavicon") },
        { IsActiveRole, QByteArrayLiteral("isActive") },
        { HasLoadedMemberRole, QByteArrayLiteral("hasLoadedMember") },
        { PaletteModeRole, QByteArrayLiteral("paletteMode") },
        { FillARole, QByteArrayLiteral("fillA") },
        { FillBRole, QByteArrayLiteral("fillB") },
        { RingARole, QByteArrayLiteral("ringA") },
        { RingBRole, QByteArrayLiteral("ringB") },
        { RingTLRole, QByteArrayLiteral("ringTL") },
        { RingTRRole, QByteArrayLiteral("ringTR") },
        { RingBRRole, QByteArrayLiteral("ringBR") },
        { RingBLRole, QByteArrayLiteral("ringBL") },
        { LightSilhouetteRole, QByteArrayLiteral("lightSilhouette") },
    };
}

void EssentialsModel::setTabManager(TabManager* manager)
{
    if (m_tabManager == manager)
        return;

    if (m_structureConn) {
        QObject::disconnect(m_structureConn);
        m_structureConn = {};
    }
    if (m_workspaceConn) {
        QObject::disconnect(m_workspaceConn);
        m_workspaceConn = {};
    }

    m_tabManager = manager;
    if (m_tabManager) {
        m_structureConn = QObject::connect(
            m_tabManager,
            &TabManager::structureChanged,
            this,
            &EssentialsModel::rebuildSlots);
        m_workspaceConn = QObject::connect(
            m_tabManager,
            &TabManager::activeWorkspaceChanged,
            this,
            &EssentialsModel::rebuildSlots);
    }

    emit tabManagerChanged();
    rebuildSlots();
}

int EssentialsModel::slotIndexForTab(int tabId) const
{
    if (tabId < 0)
        return -1;
    for (int i = 0; i < m_slots.size(); ++i) {
        if (m_slots.at(i).tabId == tabId)
            return i;
        if (m_slots.at(i).isStack && m_tabManager) {
            if (auto const* st = m_tabManager->stackById(m_slots.at(i).stackId)) {
                if (st->memberTabIds.contains(tabId))
                    return i;
            }
        }
    }
    return -1;
}

int EssentialsModel::slotIndexForStack(QString const& stackId) const
{
    if (stackId.isEmpty())
        return -1;
    for (int i = 0; i < m_slots.size(); ++i) {
        if (m_slots.at(i).isStack && m_slots.at(i).stackId == stackId)
            return i;
    }
    return -1;
}

EssentialSlotRow const* EssentialsModel::slotAt(int index) const
{
    if (index < 0 || index >= m_slots.size())
        return nullptr;
    return &m_slots.at(index);
}

namespace {

FaviconPalette::PaletteResult uniform_glow_palette(QColor const& baseColor, bool darkMode)
{
    FaviconPalette::PaletteResult result;
    result.mode = FaviconPalette::Mode::Solid;
    QColor c = baseColor.isValid() ? baseColor : QColor(QStringLiteral("#7AA2F7"));
    QColor fill = c;
    fill.setAlphaF(darkMode ? 0.22f : 0.16f);
    QColor ring = c;
    ring.setAlphaF(0.92f);
    result.fillA = fill;
    result.fillB = fill;
    result.ringA = ring;
    result.ringB = ring;
    result.ringTL = ring;
    result.ringTR = ring;
    result.ringBR = ring;
    result.ringBL = ring;
    return result;
}

FaviconPalette::PaletteResult quiet_glass_palette()
{
    FaviconPalette::PaletteResult result;
    result.mode = FaviconPalette::Mode::None;
    result.fillA = QColor(0, 0, 0, 0);
    result.fillB = QColor(0, 0, 0, 0);
    result.ringA = QColor(0, 0, 0, 0);
    result.ringB = QColor(0, 0, 0, 0);
    result.ringTL = QColor(0, 0, 0, 0);
    result.ringTR = QColor(0, 0, 0, 0);
    result.ringBR = QColor(0, 0, 0, 0);
    result.ringBL = QColor(0, 0, 0, 0);
    return result;
}

}

QVector<EssentialSlotRow> EssentialsModel::buildSlots()
{
    QVector<EssentialSlotRow> result;
    if (!m_tabManager)
        return result;

    auto const* cfg = RavelConfig::instance();
    QString const glowMode = cfg ? cfg->essentialGlow() : QStringLiteral("favicon");
    bool const darkMode = cfg ? cfg->darkMode() : true;
    QColor const fallbackAccent = m_tabManager->activeWorkspaceAccent();
    QColor const osAccent = cfg ? cfg->osAccent() : fallbackAccent;
    auto const& slotKeys = m_tabManager->essentialSlots();

    auto resolvePalette = [&](QString const& url, QString const& faviconSource, QColor const& themeColor) {
        if (glowMode == QStringLiteral("workspace"))
            return uniform_glow_palette(fallbackAccent, darkMode);
        if (glowMode == QStringLiteral("os-theme"))
            return uniform_glow_palette(osAccent, darkMode);
        if (glowMode == QStringLiteral("none"))
            return quiet_glass_palette();
        QString const origin = FaviconPalette::originKeyForUrl(url);
        return m_palette.sampleForOrigin(origin, faviconSource, themeColor, fallbackAccent);
    };

    for (QString const& slotKey : slotKeys) {
        if (slotKey.startsWith(QStringLiteral("tab:"))) {
            bool ok = false;
            int const tabId = slotKey.mid(4).toInt(&ok);
            if (!ok)
                continue;
            auto const* tab = m_tabManager->tabById(tabId);
            if (!tab || !tab->isEssential || !tab->stackId.isEmpty())
                continue;

            auto const palette = resolvePalette(tab->url, tab->faviconSource, tab->themeColor);

            EssentialSlotRow row;
            row.slotId = slotKey;
            row.isStack = false;
            row.tabId = tab->id;
            row.title = tab->title;
            row.url = tab->url;
            row.memberCount = 1;
            row.favicons = QStringList { tab->faviconSource };
            row.activeFavicon = tab->faviconSource;
            row.isActive = tab->isActive;
            row.hasLoadedMember = tab->isLoaded && !tab->explicitlyUnloaded;
            row.paletteMode = palette.modeString();
            row.fillA = palette.fillA;
            row.fillB = palette.fillB;
            row.ringA = palette.ringA;
            row.ringB = palette.ringB;
            row.ringTL = palette.ringTL;
            row.ringTR = palette.ringTR;
            row.ringBR = palette.ringBR;
            row.ringBL = palette.ringBL;
            row.lightSilhouette = palette.lightSilhouette;
            result.append(row);
        } else if (slotKey.startsWith(QStringLiteral("stack:"))) {
            QString const stackId = slotKey.mid(6);
            auto const* stack = m_tabManager->stackById(stackId);
            if (!stack || !stack->isEssential || stack->memberTabIds.isEmpty())
                continue;

            TabEntry const* firstTab = nullptr;
            TabEntry const* mruTab = nullptr;
            TabEntry const* activeTab = nullptr;
            TabEntry const* bestLoadedTab = nullptr;
            QStringList favicons;
            int validMembers = 0;
            bool hasLoadedMember = false;

            for (int memberId : stack->memberTabIds) {
                auto const* member = m_tabManager->tabById(memberId);
                if (!member)
                    continue;
                ++validMembers;
                favicons.append(member->faviconSource);
                if (!firstTab)
                    firstTab = member;
                if (member->id == stack->mruTabId)
                    mruTab = member;
                if (member->isActive)
                    activeTab = member;
                if (member->isLoaded && !member->explicitlyUnloaded) {
                    hasLoadedMember = true;
                    if (!bestLoadedTab
                        || member->lastActivatedMs > bestLoadedTab->lastActivatedMs
                        || (member->lastActivatedMs == bestLoadedTab->lastActivatedMs
                            && member->lastActiveMs > bestLoadedTab->lastActiveMs)) {
                        bestLoadedTab = member;
                    }
                }
            }
            if (!firstTab || validMembers == 0)
                continue;

            TabEntry const* repTab = nullptr;
            if (activeTab)
                repTab = activeTab;
            else if (mruTab && mruTab->isLoaded && !mruTab->explicitlyUnloaded)
                repTab = mruTab;
            else if (bestLoadedTab)
                repTab = bestLoadedTab;
            else if (mruTab)
                repTab = mruTab;
            else
                repTab = firstTab;

            auto const palette = resolvePalette(repTab->url, repTab->faviconSource, repTab->themeColor);

            EssentialSlotRow row;
            row.slotId = slotKey;
            row.isStack = true;
            row.stackId = stack->id;
            row.stackName = stack->name;
            row.tabId = repTab->id;
            row.title = repTab->title;
            row.url = repTab->url;
            row.memberCount = validMembers;
            row.favicons = favicons;
            row.activeFavicon = repTab->faviconSource;
            row.isActive = (activeTab != nullptr);
            row.hasLoadedMember = hasLoadedMember;
            row.paletteMode = palette.modeString();
            row.fillA = palette.fillA;
            row.fillB = palette.fillB;
            row.ringA = palette.ringA;
            row.ringB = palette.ringB;
            row.ringTL = palette.ringTL;
            row.ringTR = palette.ringTR;
            row.ringBR = palette.ringBR;
            row.ringBL = palette.ringBL;
            row.lightSilhouette = palette.lightSilhouette;
            result.append(row);
        }
    }

    return result;
}

QList<int> EssentialsModel::changedRolesBetween(EssentialSlotRow const& a, EssentialSlotRow const& b)
{
    QList<int> roles;
    if (a.isStack != b.isStack)
        roles.append(IsStackRole);
    if (a.stackId != b.stackId)
        roles.append(StackIdRole);
    if (a.stackName != b.stackName)
        roles.append(StackNameRole);
    if (a.tabId != b.tabId)
        roles.append(TabIdRole);
    if (a.title != b.title)
        roles.append(TitleRole);
    if (a.url != b.url)
        roles.append(UrlRole);
    if (a.memberCount != b.memberCount)
        roles.append(MemberCountRole);
    if (a.favicons != b.favicons)
        roles.append(FaviconsRole);
    if (a.activeFavicon != b.activeFavicon)
        roles.append(ActiveFaviconRole);
    if (a.isActive != b.isActive)
        roles.append(IsActiveRole);
    if (a.hasLoadedMember != b.hasLoadedMember)
        roles.append(HasLoadedMemberRole);
    if (a.paletteMode != b.paletteMode)
        roles.append(PaletteModeRole);
    if (a.fillA != b.fillA)
        roles.append(FillARole);
    if (a.fillB != b.fillB)
        roles.append(FillBRole);
    if (a.ringA != b.ringA)
        roles.append(RingARole);
    if (a.ringB != b.ringB)
        roles.append(RingBRole);
    if (a.ringTL != b.ringTL)
        roles.append(RingTLRole);
    if (a.ringTR != b.ringTR)
        roles.append(RingTRRole);
    if (a.ringBR != b.ringBR)
        roles.append(RingBRRole);
    if (a.ringBL != b.ringBL)
        roles.append(RingBLRole);
    if (a.lightSilhouette != b.lightSilhouette)
        roles.append(LightSilhouetteRole);
    return roles;
}

void EssentialsModel::rebuildSlots()
{
    QVector<EssentialSlotRow> const next = buildSlots();
    int const oldCount = static_cast<int>(m_slots.size());
    int const newCount = static_cast<int>(next.size());

    if (oldCount == newCount) {
        bool sameKeys = true;
        for (int i = 0; i < oldCount; ++i) {
            if (m_slots.at(i).slotId != next.at(i).slotId) {
                sameKeys = false;
                break;
            }
        }
        if (sameKeys) {
            for (int i = 0; i < oldCount; ++i) {
                if (m_slots.at(i) == next.at(i))
                    continue;
                QList<int> const roles = changedRolesBetween(m_slots.at(i), next.at(i));
                m_slots[i] = next.at(i);
                if (!roles.isEmpty()) {
                    QModelIndex const idx = index(i, 0);
                    emit dataChanged(idx, idx, roles);
                }
            }
            return;
        }
    }

    beginResetModel();
    m_slots = next;
    endResetModel();
    if (oldCount != newCount)
        emit countChanged();
}

}
