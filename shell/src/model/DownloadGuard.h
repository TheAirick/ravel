#pragma once

#include "model/DownloadGate.h"

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

namespace Ravel {

class DownloadGuardObserver;

// RAV-57 M6: "<site> wants to download multiple files". Connects DownloadGate to the engine
// (RavelWebApplication's download gate, asked with the download's URL and the view whose page
// started it before anything is written), to every web view (page changes, user gestures,
// navigations), to the agent bridge (downloads_blocked) and to QML (the prompt bar, the notice and
// Site Controls). Site answers live in SitePrefsStore under "permission.automaticDownloads";
// private views keep theirs in memory only.
//
// A held download is never started. Allow fetches each held http(s) GET download again into the
// Downloads folder (a plain GET with the site's cookies); blob:, data: and POST files can't be
// fetched again, so a notice asks the user to start them again from the page.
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
    // properties url, tabId, privateSession, engineViewId and signals urlChanged, tabIdChanged,
    // privateSessionChanged, aboutToNavigate (a navigation from Ravel's UI), navigationStarted
    // (a top-level load began) and userGesture.
    void registerView(QObject* view);
    // A live page moved from one registered view to another (RAV-192): a prompt or notice still
    // waiting for the user shows on the page's new view.
    void movePage(QObject* from, QObject* to);

    // The prompt for a view (QML passes the RavelWebViewItem).
    Q_INVOKABLE bool promptPending(QObject* view) const;
    // The page's host as the address bar shows it ("" for a page without one: "This page").
    Q_INVOKABLE QString promptSite(QObject* view) const;
    Q_INVOKABLE int promptCount(QObject* view) const;
    // More than DownloadGate::kHeldLimit were started (the bar says "1000+ files").
    Q_INVOKABLE bool promptMore(QObject* view) const;
    Q_INVOKABLE void answerPrompt(QObject* view, bool allow);

    // Files from the page that couldn't be saved after Allow (blob:, data: and POST files, or a
    // request that failed when fetched again): the bar asks the user to start them again.
    Q_INVOKABLE int noticeCount(QObject* view) const;
    Q_INVOKABLE QStringList noticeFiles(QObject* view) const;
    Q_INVOKABLE void dismissNotice(QObject* view);
    bool hasActiveDownloadForTab(int tabId) const;
    // Only a page in Mini Ravel that is no tab can have one (RAV-305).
    bool hasActiveDownloadOutsideTabs() const;

    // Site permission "ask" | "allow" | "block". Changing it while that site's prompt is up
    // answers the prompt the same way (Ask leaves it up).
    Q_INVOKABLE QString sitePermission(QString const& siteKey, bool isPrivate = false) const;
    Q_INVOKABLE void setSitePermission(QString const& siteKey, QString const& value, bool isPrivate = false);
    // Resets every Ravel site permission of the site (today: automatic downloads).
    Q_INVOKABLE void resetSitePermissions(QString const& siteKey, bool isPrivate = false);
    void forgetOrigin(QString const& origin);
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

    // Engine-free entry points (the engine hook calls decideDownload; tests drive both directly).
    // engineViewId: the engine's id of the view whose page started the download (a view's
    // "engineViewId" property), -1 if the engine didn't say. True: save it now.
    bool decideDownload(QString const& url, QString const& filename, bool isPrivate, qint64 engineViewId, bool isGet);
    void handleDownloadAdded(quint64 downloadId, QString const& url, bool active);
    // nothingSaved: it failed before any of it arrived.
    void handleDownloadFinished(quint64 downloadId, bool failed, bool nothingSaved = false);
    void handleDownloadRemoved(quint64 downloadId);

    // Testing.
    DownloadGate& gateForTesting() { return m_gate; }
    void setClockForTesting(std::function<qint64()> clock) { m_clockForTesting = std::move(clock); }
    // Called instead of fetching released downloads (url, filename, isPrivate).
    void setFetchHandlerForTesting(std::function<void(QString const&, QString const&, bool)> handler)
    {
        m_fetchForTesting = std::move(handler);
    }
    int viewKeyFor(QObject* view) const { return m_viewKeys.value(view, -1); }
    int viewKeyForEngineView(qint64 engineViewId) const;
    // Every view the gate knows, for a failing test's log.
    QString debugState() const;
    void setActiveDownloadForTabForTesting(int tabId, bool active);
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
    QString privateKey(QString const& site, int viewKey = -1) const;
    AutoDownloadPermission permissionFor(QString const& site, bool isPrivate, int viewKey = -1) const;
    void storePermission(QString const& site, bool isPrivate, AutoDownloadPermission permission, int viewKey = -1);
    bool isAgentTab(int tabId) const;
    void dropHeld(QVector<DownloadGate::HeldDownload> const& dropped, QString const& why);
    void fetchNow(QString const& url, QString const& filename, bool isPrivate, int viewKey);
    void reportDecision(DownloadGate::Decision const& decision, QString const& url);
    void addNotice(int viewKey, QStringList const& files);
    void bumpPrompts();
    void applyAnswer(int viewKey, bool allow);
    int senderKey() const;

    DownloadGate m_gate;
    QHash<QObject*, int> m_viewKeys;
    mutable QHash<qint64, QObject*> m_engineViewCache; // engine view id -> registered view (checked on use)
    int m_nextViewKey { 1 };
    int m_explicitViewKey { -1 };
    struct PendingAllowedDownload {
        QString url;
        int tabId { -1 };
        qint64 atMs { 0 };
        quint64 pageId { 0 }; // DownloadGate::Decision::pageId
    };
    QHash<quint64, int> m_activeDownloadsById;
    QHash<quint64, quint64> m_pageByDownload; // running download id -> the page it counts for
    QVector<PendingAllowedDownload> m_pendingAllowedDownloads;
    QSet<int> m_testActiveDownloadTabs;
    QHash<quint64, QPair<int, QString>> m_refetches; // released download id -> view key, file name
    QHash<int, QStringList> m_notices; // view key -> files that couldn't be saved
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
};

}
