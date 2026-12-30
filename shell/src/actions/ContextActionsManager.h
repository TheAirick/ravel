#pragma once

#include "WorkerGroup.h"

#include "actions/ContextActionParser.h"

#include <QFileSystemWatcher>
#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <functional>
#include <optional>

namespace Ravel {

// Manages declarative "Send To Anything" right-click actions (~/.config/ravel/actions/*.toml)
// plus built-in starter actions (Copy Markdown Link, Copy Selection as Markdown, and
// auto-detected Linux CLI tools). Hot-reloads via QFileSystemWatcher and executes actions
// with zero shell interpolation.
class ContextActionsManager : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QVariantList builtinActions READ builtinActions NOTIFY actionsChanged)
    Q_PROPERTY(QVariantList customActions READ customActions NOTIFY actionsChanged)
    Q_PROPERTY(QString actionsDirPath READ actionsDirPath NOTIFY actionsChanged)
    Q_PROPERTY(QString actionsDirDisplayPath READ actionsDirDisplayPath NOTIFY actionsChanged)
    Q_PROPERTY(QStringList loadErrors READ loadErrors NOTIFY actionsChanged)

public:
    explicit ContextActionsManager(QObject* parent);
    ~ContextActionsManager() override { m_workers.stop(); }

    static ContextActionsManager* instance();
    static ContextActionsManager* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString defaultActionsDir();
    static QString findExecutableInPathDirs(QString const& program, QStringList const& pathDirs);

    QVariantList builtinActions() const;
    QVariantList customActions() const;
    QString actionsDirPath() const;
    QString actionsDirDisplayPath() const;
    QStringList loadErrors() const { return m_loadErrors; }

    Q_INVOKABLE QVariantList matchingActions(QVariantMap const& context) const;
    Q_INVOKABLE bool actionNeedsJsonPayload(QString const& actionId) const;
    Q_INVOKABLE bool actionNeedsDomExtraction(QString const& actionId) const;
    Q_INVOKABLE bool executeAction(QString const& actionId, QVariantMap const& payload);
    Q_INVOKABLE void setActionEnabled(QString const& actionId, bool enabled);
    Q_INVOKABLE void reload();
    Q_INVOKABLE bool openActionsFolder();

    // Test / verify hooks so tests NEVER touch ~/.config/ravel/actions or open a desktop file manager.
    void setActionsDirForTesting(QString const& dirPath, bool watchDir = true);
    void setSearchPathsForTesting(QStringList const& pathDirs);
    void setClipboardHookForTesting(std::function<bool(QString const&)> hook);
    void setOpenFolderHookForTesting(std::function<bool(QString const&)> hook);
    void clearTestingOverrides();
    QStringList watchedPathsForTesting() const;

signals:
    void actionsChanged();
    void actionSucceeded(QString const& actionId, QString const& label, QString const& toastMessage);
    void actionFailed(QString const& actionId, QString const& label, QString const& errorMessage);

private:
    WorkerGroup m_workers { this };
    void rebuildBuiltins();
    void loadCustomActionsFromDisk();
    void updateFileWatchers();
    bool isEffectivelyEnabled(ContextAction const& action) const;
    std::optional<ContextAction> findActionById(QString const& actionId) const;
    QStringList effectivePathDirs() const;
    QString resolveCommandExecutable(QString const& program) const;
    bool executeClipboardAction(ContextAction const& action, ContextActionPayload const& payload);
    bool executeCommandAction(ContextAction const& action, ContextActionPayload const& payload);
    bool executeSocketAction(ContextAction const& action, ContextActionPayload const& payload);

    QVector<ContextAction> m_builtinActions;
    QVector<ContextAction> m_customActions;
    QStringList m_loadedFilePaths;
    QStringList m_loadErrors;

    QFileSystemWatcher m_watcher;
    QTimer m_reloadDebounceTimer;
    bool m_watchEnabled { true };

    std::optional<QString> m_actionsDirOverride;
    std::optional<QStringList> m_searchPathsOverride;
    std::function<bool(QString const&)> m_clipboardHook;
    std::function<bool(QString const&)> m_openFolderHook;
};

}
