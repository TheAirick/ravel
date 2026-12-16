#pragma once

#include "model/DownloadGate.h"

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>

#include <functional>
#include <memory>

namespace Ravel {

class DownloadGuardObserver;

// RAV-57 M6: "<site> wants to download multiple files". Connects DownloadGate to the engine
// (RavelWebApplication's download gate and a FileDownloader observer), to every web view (page
// changes, user gestures, navigations), to the agent bridge (downloads_blocked) and to QML (the
// prompt bar and Site Controls). Site answers live in SitePrefsStore under
// "permission.automaticDownloads"; private views keep theirs in memory only.
//
// A held download never touches the disk: the engine is given a path under /dev/null, so its
// file can't be created and the download fails at once; the observer sees its URL first. Allow
// fetches each held URL again into the Downloads folder (a plain GET with the site's cookies).
class DownloadGuard : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(int revision READ revision NOTIFY promptsChanged)
    Q_PROPERTY(int permissionsRevision READ permissionsRevision NOTIFY sitePermissionsChanged)
    // Plain QObjects (TabManager, SitePrefsStore) used through their invokables, so the views'
    // test binaries don't have to link either.
    Q_PROPERTY(QObject* tabManager READ tabManager WRITE setTabManager NOTIFY tabManagerChanged)
    Q_PROPERTY(QObject* sitePrefsStore READ sitePrefsStore WRITE setSitePrefsStore NOTIFY sitePrefsStoreChanged)

public:
    static constexpr char kPermissionKey[] = "permission.automaticDownloads";
    static constexpr char kPermissionPrefix[] = "permission.";

    ~DownloadGuard() override;

    static DownloadGuard* instance();
    static DownloadGuard* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    int revision() const { return m_revision; }
    int permissionsRevision() const { return m_permissionsRevision; }

    QObject* tabManager() const { return m_tabManager; }
    void setTabManager(QObject* manager);
    QObject* sitePrefsStore() const { return m_sitePrefsStore; }
    void setSitePrefsStore(QObject* store);

    Q_INVOKABLE void attachToWebApplication();
    Q_INVOKABLE void detachFromWebApplication();

    // Every RavelWebViewItem registers itself when it is created. The guard follows its
    // properties url, tabId, privateSession and signals urlChanged, tabIdChanged,
    // privateSessionChanged, aboutToNavigate (a navigation from Ravel's UI), navigationStarted
    // (a top-level load began) and userGesture.
    void registerView(QObject* view);

    // The prompt for a view (QML passes the RavelWebViewItem).
    Q_INVOKABLE bool promptPending(QObject* view) const;
    Q_INVOKABLE QString promptSite(QObject* view) const;
    Q_INVOKABLE int promptCount(QObject* view) const;
    // More than DownloadGate::kHeldLimit were started (the bar says "1000+ files").
    Q_INVOKABLE bool promptMore(QObject* view) const;
    Q_INVOKABLE void answerPrompt(QObject* view, bool allow);

    // Files the user allowed that couldn't be saved (blob: and data: addresses, or a page that
    // only answers its own request): the bar asks the user to start them again from the page.
    Q_INVOKABLE int noticeCount(QObject* view) const;
    Q_INVOKABLE void dismissNotice(QObject* view);

    // Site permission "ask" | "allow" | "block". Changing it while that site's prompt is up
    // answers the prompt the same way (Ask leaves it up).
    Q_INVOKABLE QString sitePermission(QString const& siteKey, bool isPrivate = false) const;
    Q_INVOKABLE void setSitePermission(QString const& siteKey, QString const& value, bool isPrivate = false);
    // Resets every Ravel site permission of the site (today: automatic downloads).
    Q_INVOKABLE void resetSitePermissions(QString const& siteKey, bool isPrivate = false);
    Q_INVOKABLE static QString siteKeyForUrl(QString const& url) { return DownloadGate::siteKeyForUrl(url); }

    // Agent bridge: downloads dropped in the tab's current page.
    int downloadsBlockedForTab(int tabId) const { return m_gate.agentBlockedCountForTab(tabId); }

    // "Download Link" and the like: the user asked for this download.
    class ExplicitDownloadScope {
    public:
        explicit ExplicitDownloadScope(QObject* view);
        ~ExplicitDownloadScope();
        ExplicitDownloadScope(ExplicitDownloadScope const&) = delete;
        ExplicitDownloadScope& operator=(ExplicitDownloadScope const&) = delete;

    private:
        int m_previous { -1 };
    };

    // Engine-free entry points (the hooks call these; tests drive them directly).
    enum class StartAnswer {
        Proceed,
        Hold,
    };
    StartAnswer decideAtStart(QString const& filename, QString* holdPathOut);
    void handleDownloadAdded(quint64 downloadId, QString const& url, QString const& destination, bool isPrivate);
    void handleDownloadFinished(quint64 downloadId, bool failed);

    // Testing.
    DownloadGate& gateForTesting() { return m_gate; }
    void setClockForTesting(std::function<qint64()> clock) { m_clockForTesting = std::move(clock); }
    // Called instead of fetching released downloads (url, filename, isPrivate).
    void setFetchHandlerForTesting(std::function<void(QString const&, QString const&, bool)> handler)
    {
        m_fetchForTesting = std::move(handler);
    }
    // Called instead of cancelling a download the engine had already started.
    void setCancelHandlerForTesting(std::function<void(quint64)> handler) { m_cancelForTesting = std::move(handler); }
    int viewKeyFor(QObject* view) const { return m_viewKeys.value(view, -1); }
    // Every view the gate knows, for a failing test's log.
    QString debugState() const;
    void resetForTesting();

private slots:
    void onViewTabIdChanged();
    void onViewPrivateChanged();
    void onViewUrlChanged();
    void onViewAboutToNavigate();
    void onViewNavigationStarted();
    void onViewUserGesture();
    void onViewDestroyed(QObject* view);
    void onTabClosed(int tabId);
    void onPrivateSessionReset();

signals:
    void promptsChanged();
    void sitePermissionsChanged();
    void tabManagerChanged();
    void sitePrefsStoreChanged();

private:
    // One guard for the whole shell: QML must get it through create(), which returns instance()
    // (with a public default constructor QML would build a second one that no view reports to).
    explicit DownloadGuard(QObject* parent = nullptr);

    void installGateLookups();
    qint64 now() const;
    AutoDownloadPermission permissionFor(QString const& site, bool isPrivate) const;
    void storePermission(QString const& site, bool isPrivate, AutoDownloadPermission permission);
    bool isAgentTab(int tabId) const;
    void dropHeld(QVector<DownloadGate::HeldDownload> const& dropped, QString const& why);
    void fetchNow(QString const& url, QString const& filename, bool isPrivate, int viewKey);
    void cancelSoon(quint64 downloadId);
    void forgetFailedSoon(quint64 downloadId);
    void reportVerdict(DownloadGate::Classification const& result);
    void addNotice(int viewKey, int files);
    void bumpPrompts();
    void applyAnswer(int viewKey, bool allow);
    int senderKey() const;

    DownloadGate m_gate;
    QHash<QObject*, int> m_viewKeys;
    int m_nextViewKey { 1 };
    int m_explicitViewKey { -1 };
    DownloadGate::StartDecision m_pendingStart;
    bool m_pendingStartValid { false };
    QHash<quint64, QString> m_holdNames; // hold path id -> suggested file name
    QString m_pendingFilename;
    QHash<quint64, int> m_refetchViews; // released download id -> view key
    QHash<int, int> m_notices; // view key -> files that couldn't be saved
    quint64 m_nextHoldId { 1 };
    bool m_fetching { false };
    int m_revision { 0 };
    int m_permissionsRevision { 0 };
    QHash<QString, AutoDownloadPermission> m_privatePermissions;
    QHash<QString, AutoDownloadPermission> m_memoryPermissions; // when no SitePrefsStore is set
    QPointer<QObject> m_tabManager;
    QPointer<QObject> m_sitePrefsStore;
    std::unique_ptr<DownloadGuardObserver> m_observer;
    QElapsedTimer m_clock;
    std::function<qint64()> m_clockForTesting;
    std::function<void(QString const&, QString const&, bool)> m_fetchForTesting;
    std::function<void(quint64)> m_cancelForTesting;
};

}
