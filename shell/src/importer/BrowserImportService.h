#pragma once

#include "WorkerGroup.h"

#include "importer/ImportTypes.h"

#include <QMutex>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <atomic>
#include <functional>
#include <optional>

Q_MOC_INCLUDE("model/TabManager.h")

class QJSEngine;
class QFileDialog;

namespace Ravel {

class TabManager;

// User-initiated 1-click Browser Importer singleton (RAV-44).
// Orchestrates background discovery/snapshot/parsing on QThreadPool with
// CancelToken & deadlines, and commits deferred-load batches on the GUI thread.
// Strictly NOT exposed over AutomationServer / raveld / CLI / MCP.
class BrowserImportService : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QVariantList sources READ sources NOTIFY sourcesChanged)
    Q_PROPERTY(bool scanning READ scanning NOTIFY scanningChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QVariantMap preview READ preview NOTIFY previewChanged)
    Q_PROPERTY(QVariantMap lastResult READ lastResult NOTIFY lastResultChanged)
    Q_PROPERTY(bool sqliteAvailable READ sqliteAvailable CONSTANT)
    Q_PROPERTY(bool includeEssentials READ includeEssentials WRITE setIncludeEssentials NOTIFY importOptionsChanged)
    Q_PROPERTY(bool includeOpenTabs READ includeOpenTabs WRITE setIncludeOpenTabs NOTIFY importOptionsChanged)

public:
    ~BrowserImportService() override;
    static BrowserImportService* instance();
    static BrowserImportService* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    QVariantList sources() const;
    bool scanning() const { return m_scanning; }
    bool busy() const { return m_busy; }
    QVariantMap preview() const { return m_previewMap; }
    QVariantMap lastResult() const { return m_lastResultMap; }
    bool sqliteAvailable() const;
    bool includeEssentials() const { return m_includeEssentials; }
    bool includeOpenTabs() const { return m_includeOpenTabs; }

    Q_INVOKABLE void refreshSources();
    Q_INVOKABLE void previewSource(QString const& sourceId);
    Q_INVOKABLE void setTarget(QString const& spaceChoice, QString const& mode);
    Q_INVOKABLE QStringList target() const { return { m_targetSpaceChoice, m_importMode }; } // for setTarget
    Q_INVOKABLE void setIncludeEssentials(bool include);
    Q_INVOKABLE void setIncludeOpenTabs(bool include);
    // Collect the bookmarks bar in one folder; empty puts it loose into the Space, as Settings does.
    Q_INVOKABLE void setToolbarFolder(QString const& name);
    Q_INVOKABLE void setArdiaOptions(bool includeEssentials, bool includeOpenTabs);
    Q_INVOKABLE void importSelected();
    Q_INVOKABLE void closeActiveFileDialog();
    Q_INVOKABLE void chooseHtmlFile();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE bool undoLastImport();
    Q_INVOKABLE void bindTabManager(Ravel::TabManager* manager);
    Q_INVOKABLE QVariantList eligibleTargetSpaces() const;

    // Testing hooks (sandbox-first; never exposed to automation socket)
    void setImportEnvForTesting(ImportEnv const& env);
    void clearImportEnvOverrideForTesting();
    QStringList probedPathsForTesting() const;
    void clearProbedPathsForTesting();
    void previewHtmlFileForTesting(QString const& path);
    void setWorkerHookForTesting(std::function<void()> hook);
    bool waitForIdleForTesting(int timeoutMs = 10000);
    QString lastBatchIdForTesting() const { return m_lastBatchId; }

signals:
    void sourcesChanged();
    void scanningChanged();
    void busyChanged();
    void previewChanged();
    void lastResultChanged();
    void importOptionsChanged();

private:
    WorkerGroup m_workers;
    explicit BrowserImportService(QObject* parent = nullptr);

    ImportEnv effectiveEnv() const;
    ImportProbeHook makeProbeHook();
    void startHtmlPreview(QString const& filePath);
    void recomputePreviewForTarget();
    QString resolveTargetWorkspaceIdForPreview() const;
    QString computeNewSpaceName() const;
    QString formatResultSummary(
        bool isArdiaSession,
        int addedTabs,
        int addedEssentials,
        int addedPinnedTabs,
        int addedOpenTabs,
        int addedFolders,
        int skippedDuplicates,
        int skippedUnsafe,
        int skippedCredentialed,
        int skippedOverLimit,
        bool truncated,
        bool walFallbackUsed,
        bool autoSaveEnabled,
        QString const& createdSpaceName) const;

    QPointer<TabManager> m_tabManager;
    QPointer<QFileDialog> m_activeFileDialog;
    std::optional<ImportEnv> m_envOverride;
    struct ProbeLog {
        QMutex mutex;
        QStringList paths;
    };
    std::shared_ptr<ProbeLog> m_probes = std::make_shared<ProbeLog>();
    std::function<void()> m_workerHook;

    QVector<ImportProfile> m_profiles;
    std::optional<ImportProfile> m_htmlProfile;

    quint64 m_scanGen { 0 };
    quint64 m_previewJobId { 0 };
    bool m_scanning { false };
    bool m_busy { false };
    CancelToken m_cancelToken;

    QString m_selectedSourceId;
    QString m_targetSpaceChoice { QStringLiteral("new") };
    QString m_importMode { QStringLiteral("pinned") };
    bool m_includeEssentials { true };
    bool m_includeOpenTabs { true };
    QString m_toolbarFolder;

    std::optional<ImportTree> m_cachedTree;
    std::optional<ImportPlan> m_cachedFullPlan;
    QVariantMap m_previewMap;
    QVariantMap m_lastResultMap;

    QString m_lastBatchId;
    QString m_lastCreatedSpaceId;
};

} // namespace Ravel
