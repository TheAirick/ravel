#pragma once

#include "engine/FaviconPalette.h"
#include "model/TabManager.h"

#include <QAbstractListModel>
#include <QColor>
#include <QMetaObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVector>

namespace Ravel {

struct EssentialSlotRow {
    QString slotId;
    bool isStack { false };
    QString stackId;
    QString stackName;
    int tabId { -1 };
    QString title;
    QString url;
    int memberCount { 1 };
    QStringList favicons;
    QString activeFavicon;
    bool isActive { false };
    bool hasLoadedMember { false };
    QString paletteMode { QStringLiteral("none") };
    QColor fillA;
    QColor fillB;
    QColor ringA;
    QColor ringB;
    QColor ringTL;
    QColor ringTR;
    QColor ringBR;
    QColor ringBL;
    bool lightSilhouette { false };

    bool operator==(EssentialSlotRow const& other) const = default;
};

// Top-grid Essentials model (standalone Essential tiles + Stacked Essential tiles, §2.5 & §3.1–§3.4).
// Backed by TabManager and cached FaviconPalette sampling.
class EssentialsModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(Ravel::TabManager* tabManager READ tabManager WRITE setTabManager NOTIFY tabManagerChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)

public:
    enum Roles {
        SlotIdRole = Qt::UserRole + 1,
        IsStackRole,
        StackIdRole,
        StackNameRole,
        TabIdRole,
        TitleRole,
        UrlRole,
        MemberCountRole,
        FaviconsRole,
        ActiveFaviconRole,
        IsActiveRole,
        HasLoadedMemberRole,
        PaletteModeRole,
        FillARole,
        FillBRole,
        RingARole,
        RingBRole,
        RingTLRole,
        RingTRRole,
        RingBRRole,
        RingBLRole,
        LightSilhouetteRole,
    };
    Q_ENUM(Roles)

    explicit EssentialsModel(QObject* parent = nullptr);
    ~EssentialsModel() override = default;

    int rowCount(QModelIndex const& parent = QModelIndex()) const override;
    QVariant data(QModelIndex const& index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    TabManager* tabManager() const { return m_tabManager.data(); }
    void setTabManager(TabManager* manager);

    Q_INVOKABLE int slotIndexForTab(int tabId) const;
    Q_INVOKABLE int slotIndexForStack(QString const& stackId) const;

    EssentialSlotRow const* slotAt(int index) const;

signals:
    void tabManagerChanged();
    void countChanged();

private:
    QVector<EssentialSlotRow> buildSlots();
    void rebuildSlots();
    static QList<int> changedRolesBetween(EssentialSlotRow const& a, EssentialSlotRow const& b);

    QPointer<TabManager> m_tabManager;
    QMetaObject::Connection m_structureConn;
    QMetaObject::Connection m_workspaceConn;
    QMetaObject::Connection m_configConn;
    FaviconPalette m_palette;
    QVector<EssentialSlotRow> m_slots;
};

}
