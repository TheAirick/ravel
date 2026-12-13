#pragma once

#include "lifecycle/CgroupFreezer.h"
#include "lifecycle/PsiMemoryMonitor.h"

#include <QHash>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVector>

#include <functional>

Q_MOC_INCLUDE("config/RavelConfig.h")
Q_MOC_INCLUDE("media/MediaController.h")
Q_MOC_INCLUDE("model/TabManager.h")

namespace Ravel {

class MediaController;
class RavelConfig;
class RavelWebViewItem;
class TabManager;
struct TabEntry;

// Orchestrates Ravel's two-stage Linux-native tab lifecycle engine:
// - Stage 1: Kernel cgroup v2 freezing (0.0% CPU, <5 ms instant wake) via CgroupFreezer
// - Stage 2: Long-idle or Linux PSI memory-pressure 0-RAM discard with safe in-memory snapshot/restore
class TabLifecycleManager : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(int frozenTabCount READ frozenTabCount NOTIFY statsChanged)
    Q_PROPERTY(int discardedTabCount READ discardedTabCount NOTIFY statsChanged)
    Q_PROPERTY(QString freezeBackend READ freezeBackend NOTIFY backendChanged)
    Q_PROPERTY(bool freezeAvailable READ freezeAvailable NOTIFY backendChanged)
    Q_PROPERTY(bool psiAvailable READ psiAvailable NOTIFY psiAvailableChanged)
    Q_PROPERTY(qint64 lastPsiDiscardMs READ lastPsiDiscardMs NOTIFY statsChanged)

public:
    static constexpr int kSweepIntervalMs = 15000;
    static constexpr qint64 kMinPsiDiscardIdleMs = 10000;

    // Non-default constructor signature ensures Qt6 QML_SINGLETON always routes through create() -> instance().
    explicit TabLifecycleManager(bool standaloneForTesting, QObject* parent = nullptr);
    ~TabLifecycleManager() override;

    static TabLifecycleManager* instance();
    static TabLifecycleManager* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    Q_INVOKABLE void bind(
        Ravel::TabManager* tabManager,
        Ravel::MediaController* mediaController = nullptr,
        Ravel::RavelConfig* config = nullptr);

    int frozenTabCount() const { return m_frozenTabCount; }
    int discardedTabCount() const { return m_discardedTabCount; }
    QString freezeBackend() const { return m_freezer.backend(); }
    bool freezeAvailable() const { return m_freezer.isAvailable(); }
    bool psiAvailable() const { return m_psiMonitor.psiAvailable(); }
    qint64 lastPsiDiscardMs() const { return m_lastPsiDiscardMs; }
    double lastThawLatencyMs() const { return m_freezer.lastThawLatencyMs(); }

    Q_INVOKABLE bool canFreezeTab(int tabId) const;
    Q_INVOKABLE bool freezeTabNow(int tabId);
    Q_INVOKABLE bool thawTabNow(int tabId);
    Q_INVOKABLE void discardTabNow(int tabId);
    Q_INVOKABLE void runLifecycleSweepNow(qint64 nowMs = -1);
    Q_INVOKABLE void thawAllAndShutdown();

    bool isTabExempt(int tabId, bool forFreeze) const;
    int selectPsiDiscardCandidate() const;

    CgroupFreezer& freezer() { return m_freezer; }
    CgroupFreezer const& freezer() const { return m_freezer; }
    PsiMemoryMonitor& psiMonitor() { return m_psiMonitor; }
    PsiMemoryMonitor const& psiMonitor() const { return m_psiMonitor; }

    static qint64 freezeThresholdMs(QString const& setting);
    static qint64 discardThresholdMs(QString const& setting);

    void setClockForTesting(std::function<qint64()> clockMs);

signals:
    void statsChanged();
    void backendChanged();
    void psiAvailableChanged();
    void tabDiscardCompleted(int tabId);

private:
    RavelConfig* effectiveConfig() const;
    qint64 currentTimeMs() const;
    bool isTabExemptEntry(TabEntry const& tab, bool forFreeze) const;
    void connectTabWebView(int tabId, RavelWebViewItem* view);
    void syncTabWebContentPid(int tabId, RavelWebViewItem* view);
    void thawTabSync(int tabId);
    void enforceExemptionsNow();
    void syncConfigToMonitors();
    void handlePidFrozenChanged(qint64 pid, bool frozen);
    void handleMemoryPressure(QString const& level, double avg10);
    void discardTabAsync(int tabId, bool isPsiDiscard = false);
    void recomputeStats();
    void disconnectAllBindings();

    QPointer<TabManager> m_tabManager;
    QPointer<MediaController> m_mediaController;
    QPointer<RavelConfig> m_configOverride;

    QVector<QMetaObject::Connection> m_managerConns;
    QHash<int, QMetaObject::Connection> m_webViewPidConns;

    CgroupFreezer m_freezer;
    PsiMemoryMonitor m_psiMonitor;
    QTimer m_sweepTimer;
    QSet<int> m_discardInFlightTabs;

    int m_frozenTabCount { 0 };
    int m_discardedTabCount { 0 };
    qint64 m_lastPsiDiscardMs { 0 };
    std::function<qint64()> m_clockForTesting;
};

}
