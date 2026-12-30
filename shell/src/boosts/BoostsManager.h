#pragma once

#include <QFileSystemWatcher>
#include <QHash>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include <functional>
#include <optional>

Q_MOC_INCLUDE("model/TabManager.h")

namespace Ravel {

class RavelConfig;
class RavelWebViewItem;
class TabManager;

// Declarative Per-Site Boosts manager (~/.config/ravel/boosts/<domain>.css / .js)
// with live QFileSystemWatcher hot-reload across all open matching tabs (RAV-12).
//
// Security guarantees:
// - Strictly http:// and https:// URLs ONLY (never ravel://, file://, about:, data:, javascript:).
// - Fail-closed lowercase domain matching (exact + parent apex, parent-first then specific).
// - JavaScript boosts strictly opt-in behind [boosts] allow_js = true (default false),
//   executed at most once per navigation generation on top-level load finish.
// - Per-file 256 KiB size cap via SafeFileRead (follows normal dotfiles/NixOS symlinks
//   while rejecting FIFOs/devices/directories and path traversal).
class BoostsManager : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QVariantList discoveredDomains READ discoveredDomains NOTIFY boostsChanged)
    Q_PROPERTY(QString boostsDirPath READ boostsDirPath NOTIFY boostsChanged)
    Q_PROPERTY(QString boostsDirDisplayPath READ boostsDirDisplayPath NOTIFY boostsChanged)
    Q_PROPERTY(int activeBoostCount READ activeBoostCount NOTIFY boostsChanged)

public:
    static constexpr qint64 kMaxBoostFileBytes = 256 * 1024; // 256 KiB

    explicit BoostsManager(QObject* parent);
    ~BoostsManager() override = default;

    static BoostsManager* instance();
    static BoostsManager* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString defaultBoostsDir();
    static bool isWebBoostEligibleUrl(QString const& rawUrl, QString* outNormalizedHost = nullptr);
    static QStringList matchingDomainsForHost(QString const& normalizedHost);
    static QString parseBoostFilenameDomain(QString const& fileName, QString* outKind = nullptr);
    static QString buildCssInjectionScript(QString const& cssText);
    static QString buildJsInjectionScript(QString const& jsText);
    static QString starterBoostTemplate(QString const& domain);

    QString boostsDirPath() const;
    QString boostsDirDisplayPath() const;
    int activeBoostCount() const;

    Q_INVOKABLE void bindTabManager(Ravel::TabManager* tabManager);
    Q_INVOKABLE QVariantList discoveredDomains() const;
    Q_INVOKABLE QVariantMap boostStateForUrl(QString const& rawUrl) const;
    Q_INVOKABLE void setDomainEnabled(QString const& domain, bool enabled);
    Q_INVOKABLE QVariantMap createStarterBoost(QString const& rawDomain);
    Q_INVOKABLE bool openBoostFile(QString const& domain);
    Q_INVOKABLE bool openBoostsFolder();
    Q_INVOKABLE void reload();
    Q_INVOKABLE QStringList scriptDomains() const;
    Q_INVOKABLE bool confirmScripts(QStringList const& domains, int revision);
    Q_PROPERTY(int scriptRevision READ scriptRevision NOTIFY boostsChanged)
    int scriptRevision() const { return m_scriptRevision; }

    QString combinedCssForUrl(QString const& rawUrl, bool isPrivate = false) const;
    QString combinedJsForUrl(QString const& rawUrl, bool isPrivate = false) const;
    void applyCssToView(RavelWebViewItem* view);
    void applyBoostsOnLoadFinished(RavelWebViewItem* view, QString const& loadedUrl);
    void applyCssToAllOpenViews();

    // Test & verification hooks (never touch live user ~/.config/ravel/boosts).
    void setBoostsDirForTesting(QString const& dirPath, bool watchDir = true);
    void setConfigForTesting(RavelConfig* config);
    void setOpenFolderHookForTesting(std::function<bool(QString const&)> hook);
    void clearTestingOverrides();
    QStringList watchedPathsForTesting() const;

signals:
    void boostsChanged();

private:
    enum class BoostKind { Css, Js };
    QString combinedForUrl(QString const& rawUrl, BoostKind kind) const;
    struct DomainBoostFiles {
        bool hasCss { false };
        bool hasJs { false };
        QString cssContent;
        QString jsContent;
        QString cssPath;
        QString jsPath;
        QByteArray jsHash;
    };

    RavelConfig* effectiveConfig() const;
    void connectConfigSignals();
    void attachViewSignals(RavelWebViewItem* view);
    void loadFromDisk();
    void updateFileWatchers();

    int m_scriptRevision { 0 };
    QMap<QString, DomainBoostFiles> m_boosts;
    QStringList m_watchedFilePaths;
    QString m_folderAboveBoosts; // watched for boosts/, or a folder above it, to appear

    QFileSystemWatcher m_watcher;
    QTimer m_reloadDebounceTimer;
    bool m_watchEnabled { true };

    QPointer<TabManager> m_tabManager;
    QPointer<RavelConfig> m_configOverride;
    QMetaObject::Connection m_configConn;
    QHash<RavelWebViewItem*, QVector<QMetaObject::Connection>> m_viewLoadConnections;
    QHash<RavelWebViewItem*, quint64> m_jsAppliedGeneration;
    QSet<RavelWebViewItem*> m_viewsWithBoostCss;

    bool m_lastBoostsEnabled { true };
    bool m_lastBoostsAllowJs { false };
    QStringList m_lastDisabledDomains;

    std::optional<QString> m_boostsDirOverride;
    std::function<bool(QString const&)> m_openFolderHook;
};

}
