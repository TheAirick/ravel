#pragma once

#include "credentials/SecretServiceClient.h"
#include "model/AgentSessionFile.h"

#include <AK/RefPtr.h>
#include <LibWebView/BrowsingSession.h>

#include <QByteArray>
#include <QHash>
#include <QMap>
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

namespace Ravel {

class RavelConfig;
class RavelWebViewItem;
class TabManager;

// RAV-130: keeps the Automation Space's own logins (cookies and local storage) between restarts.
//
// Ladybird has two sets of site data at a time: the person's, on disk, and one private set in memory.
// The Automation Space uses the private one, and this store writes that set, encrypted, to one file
// beside Ladybird.db and puts it back at start. The key is in the system keyring (Secret Service).
//
// Rules:
//   - It only ever reads and fills the private set. The person's set is never touched.
//   - The private set is shared with every Sandboxed Space, so nothing is kept while the person has
//     one: the agents' logins are saved, taken out of memory, and come back when none is left.
//   - When the Automation Space stops using the private set, that set is replaced, so no other Space
//     ever gets it.
//   - A file that can't be opened is set aside and tried again at every start, until it opens, the
//     person signs the agents out, or there are more than kMaxSetAsideFiles.
//   - Without an open keyring nothing is written and the logins are wiped at exit, as before.
//   - With local automation off, nothing is read, unlocked or changed.
//   - Cookie names, values and sites never reach a log, the CLI or MCP.
class AgentSessionStore : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    // "off" (automation is off), "shared" (the Space uses the person's logins), "private",
    // "loading", "kept", or why nothing is kept: "no-keyring", "locked", "no-answer",
    // "keyring-error", "file-error", "other-space" (a Space is Sandboxed), "not-saving" (this run
    // saves nothing at all). "not-deleted": the logins are private now, but the saved ones could not
    // be deleted.
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    // The saved logins could not be opened this time; they were set aside and agents start fresh.
    Q_PROPERTY(bool previousUnreadable READ previousUnreadable NOTIFY stateChanged)
    Q_PROPERTY(bool canTryAgain READ canTryAgain NOTIFY stateChanged)
    // There are saved logins on disk, whatever the Automation Space uses now.
    Q_PROPERTY(bool hasSavedLogins READ hasSavedLogins NOTIFY stateChanged)
    // What Settings and the welcome say while agents and a Sandboxed Space use the same logins, and
    // about switching AI off (or hiding the Automation Space) then; empty while they don't.
    Q_PROPERTY(QString sharedLoginsText READ sharedLoginsText NOTIFY stateChanged)
    Q_PROPERTY(QString switchOffText READ switchOffText NOTIFY stateChanged)
    // RAV-243: the same warning for the other settings that end the person's Sandboxed logins: another
    // choice of agents' logins, AI on, and the Automation Space shown. Empty where nothing happens.
    Q_PROPERTY(QString changeLoginsText READ changeLoginsText NOTIFY stateChanged)
    Q_PROPERTY(QString aiOnText READ aiOnText NOTIFY stateChanged)
    Q_PROPERTY(QString showSpaceText READ showSpaceText NOTIFY stateChanged)
    // The same for the welcome, where picking a helper turns on both AI and the Space (RAV-248).
    Q_PROPERTY(QString aiAndSpaceOnText READ aiAndSpaceOnText NOTIFY stateChanged)

public:
    static constexpr int kDebounceMs = 1500;
    static constexpr int kRefreshIntervalMs = 5000;
    static constexpr int kLoadDeadlineMs = 8000;
    static constexpr int kQuitWaitMs = 4000;
    static constexpr int kMaxSetAsideFiles = 5;

    explicit AgentSessionStore(bool standaloneForTesting, QObject* parent = nullptr);
    ~AgentSessionStore() override;

    static AgentSessionStore* instance();
    static AgentSessionStore* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    static QString defaultFilePath();
    static QMap<QString, QString> keyAttributes(QByteArray const& keyId = {});
    // Whether pages in the private session must wait for saved logins at start (AgentSessionGate).
    static bool hasLoginsToLoad(RavelConfig const& config, QString const& filePath);

    // Starts watching the settings and the Spaces. An empty path means this run saves nothing.
    void start(
        RavelConfig* config,
        TabManager* tabManager,
        QString const& filePath,
        std::shared_ptr<SecretServiceClient> keyring);
    // Saves once more and stops. Waits at most kQuitWaitMs plus one unanswered keyring call.
    void shutdown();

    QString state() const { return m_state; }
    bool previousUnreadable() const { return m_previousUnreadable; }
    bool canTryAgain() const;
    bool hasSavedLogins() const;
    QString sharedLoginsText() const;
    QString switchOffText() const;
    QString changeLoginsText() const;
    QString aiOnText() const;
    QString showSpaceText() const;
    QString aiAndSpaceOnText() const;
    // What both say about the agents' logins otherwise. `mode` is the Automation Space's
    // spaceEffectiveLoginsMode(); empty when it uses the person's logins. "Here" is that Space.
    Q_INVOKABLE static QString ownLoginsText(QString const& mode, QString const& state);

    // Signs the agents out everywhere: deletes the saved logins and their key, empties the live
    // session and reloads its pages. False if the saved file could not be deleted.
    Q_INVOKABLE bool signOutAgents();
    // After the person unlocked or started their keyring, or to delete what could not be deleted.
    Q_INVOKABLE void tryAgain();

    void saveSoon();
    bool saveNow(int waitMs);
    bool waitForIdle(int timeoutMs);

    void setLoadDeadlineForTesting(int ms) { m_loadDeadline.setInterval(ms); }

signals:
    void stateChanged();
    // Pages in the private session may load now.
    void readyForPages();

private:
    enum class Mode {
        NotStarted,
        Off,
        Shared,
        Private,
        OtherSpace,
        Keep,
    };
    enum class LoadStatus {
        Ok,
        NoKeyring,
        Locked,
        NoAnswer,
        KeyringError,
        FileError,
    };
    struct LoadResult {
        LoadStatus status { LoadStatus::Ok };
        bool previousUnreadable { false };
        AgentSessionFile::Contents contents;
    };
    struct Job {
        enum class Type {
            Load,
            Save,
            DeleteOldKeys, // the keys in the list of old keys
            DropKey, // the key in use too
            ForgetKey, // only from memory
        } type;
        quint64 id { 0 }; // Load: which load; Save: which sign-out generation it belongs to
        AgentSessionFile::Contents contents;
    };

    // GUI thread
    void refresh();
    Mode wantedMode() const;
    void enterMode(Mode next);
    void startLoading();
    void finishLoading(quint64 id, LoadResult result);
    void setState(QString const& state);
    void letPagesLoad();
    void attachToSession();
    void detachFromSession();
    void onPrivateSessionReset();
    void replaceSession();
    void restore(AgentSessionFile::Contents const& contents);
    AgentSessionFile::Contents capture();
    bool queueSave();
    bool deleteSaved();
    void onSaveFinished(quint64 generation, LoadStatus status);
    void watchView(int tabId, RavelWebViewItem* view);
    void enqueue(Job job);

    // Worker thread
    void run();
    LoadResult load();
    LoadStatus save(quint64 generation, AgentSessionFile::Contents const& contents);
    LoadStatus makeKey();
    static LoadStatus fromKeyring(SecretStoreStatus status);

    void dropKey();
    void deleteOldKeys();
    // Adds to the list of keys to delete. m_fileMutex must be held.
    void listOldKeys(QList<QByteArray> const& keyIds) const;

    // Newest first.
    static QStringList setAsideFiles(QString const& filePath);
    static QString oldKeysPath(QString const& filePath);
    bool setAside(QString const& path) const;
    // Down to kMaxSetAsideFiles, `cantOpen` first, then the oldest. m_fileMutex must be held.
    void dropSurplusSetAside(QStringList const& cantOpen) const;

    bool m_started { false };
    bool m_shutdown { false };
    bool m_refreshing { false };
    bool m_refreshAgain { false };
    Mode m_mode { Mode::NotStarted };
    bool m_loaded { false };
    bool m_replacingSession { false };
    // A Sandboxed Space may have used the private session since it was last replaced.
    bool m_sessionMayBeMixed { false };
    bool m_sharesLogins { false };
    // Which setting would replace the private session while a Sandboxed Space uses it, besides the ones
    // that do whenever m_sharesLogins.
    enum class AlsoSignsOut {
        Nothing,
        PickingPrivate,
        AiOn,
        ShowingSpace,
        AiAndSpaceOn, // only both together
    };
    AlsoSignsOut wantedAlsoSignsOut(Mode mode, bool otherSpaceSandboxed) const;
    AlsoSignsOut m_alsoSignsOut { AlsoSignsOut::Nothing };
    bool m_previousUnreadable { false };
    QString m_state { QStringLiteral("off") };
    QString m_filePath;
    quint64 m_loadId { 0 };

    QPointer<RavelConfig> m_config;
    QPointer<TabManager> m_tabManager;
    QHash<int, QVector<QMetaObject::Connection>> m_viewConns;
    RefPtr<WebView::BrowsingSession> m_session;
    QHash<QString, AgentSessionFile::SiteStorage> m_sites;
    QSet<QString> m_changedSites;
    AgentSessionFile::Contents m_lastQueued;
    bool m_hasQueued { false };
    QTimer m_saveTimer;
    QTimer m_refreshTimer;
    QTimer m_loadDeadline;

    std::shared_ptr<SecretServiceClient> m_keyring;

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::deque<Job> m_jobs;
    bool m_busy { false };
    bool m_stop { false };
    std::thread m_thread;

    // Held while the file is written or deleted; a write only goes ahead if nobody signed out since.
    std::mutex m_fileMutex;
    std::atomic<quint64> m_generation { 0 };

    // Worker thread only.
    QByteArray m_key;
    QByteArray m_keyId;
    // Set-aside files that opened; they go once their logins are in the current file.
    QStringList m_openedSetAside;
    bool m_saveFailureLogged { false };
};

}
