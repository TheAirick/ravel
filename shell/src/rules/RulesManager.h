#pragma once

// RAV-48 step 5: loads the rules files, keeps them live, and answers "which rule decides this tab".
//
// - Reads $XDG_CONFIG_HOME/ravel/rules.toml, then rules.d/*.toml in file-name order (or only the
//   file given with --rules). Temporary profiles, --smoke-test and RAVEL_NO_SESSION=1 runs read
//   no user rules unless --rules is given.
// - Watches the files and their folders (editors save by writing a new file and renaming it).
//   Changes are debounced by 200 ms, parsed, and swapped in at once, so a save is live well
//   inside 300 ms.
// - A file with a syntax error keeps its last good rules (in memory). [rules] enabled = false in
//   config.toml ignores every rules file.
// - Rule results for tabs are cached per (host or URL, folders, Space, kind); a reload clears it.
//
// It never writes a rules file, except once to create the commented starter template when the
// user clicks "Create rules.toml".

#include "lifecycle/SleepPolicy.h"
#include "rules/RulesFile.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>
#include <QTimer>
#include <QVariantList>

Q_MOC_INCLUDE("config/RavelConfig.h")
Q_MOC_INCLUDE("model/TabManager.h")

namespace Ravel {

class RavelConfig;
class TabManager;
struct TabEntry;

class RulesManager : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(QVariantList approvals READ approvals NOTIFY viewChanged)
    Q_PROPERTY(int revision READ revision NOTIFY viewChanged)
    Q_PROPERTY(bool readsUserFiles READ readsUserFiles NOTIFY viewChanged)
    Q_PROPERTY(bool enabled READ enabled NOTIFY viewChanged)
    Q_PROPERTY(QString mainFilePath READ mainFilePath NOTIFY viewChanged)
    Q_PROPERTY(QString mainFileDisplay READ mainFileDisplay NOTIFY viewChanged)
    Q_PROPERTY(bool mainFileExists READ mainFileExists NOTIFY viewChanged)
    Q_PROPERTY(QVariantList files READ files NOTIFY viewChanged)
    Q_PROPERTY(QVariantList problems READ problems NOTIFY viewChanged)
    Q_PROPERTY(QVariantList syntaxErrors READ syntaxErrors NOTIFY viewChanged)
    Q_PROPERTY(QVariantList rules READ ruleRows NOTIFY viewChanged)
    Q_PROPERTY(int ruleCount READ ruleCount NOTIFY viewChanged)
    Q_PROPERTY(int problemCount READ problemCount NOTIFY viewChanged)
    Q_PROPERTY(QString reloadedAt READ reloadedAt NOTIFY viewChanged)

public:
    static constexpr int kDebounceMs = 200;
    static constexpr int kMaxDebounceWaitMs = 1000; // a file saved non-stop still reloads
    // Files up to this size in all are parsed at once; bigger ones on a worker thread.
    static constexpr qsizetype kSyncParseBytes = 8 * 1024; // ~200 rules: a few ms at most
    static constexpr int kMaxCacheEntries = 4096;

    struct Options {
        bool readUserFiles { true };
        QString explicitFile; // --rules <file>
        QString configDir; // "" = $XDG_CONFIG_HOME/ravel
    };

    explicit RulesManager(bool standaloneForTesting, QObject* parent = nullptr);
    ~RulesManager() override;

    static RulesManager* instance();
    static RulesManager* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    // Call once before bind(). Reloads at once.
    void configure(Options const& options);
    void bind(TabManager* tabManager, RavelConfig* config);

    int revision() const { return m_revision; }
    bool readsUserFiles() const { return m_options.readUserFiles || !m_options.explicitFile.isEmpty(); }
    bool enabled() const;
    QString mainFilePath() const;
    QString mainFileDisplay() const;
    bool mainFileExists() const;
    QVariantList files() const { return m_fileRows; }
    QVariantList problems() const { return m_problemRows; }
    QVariantList syntaxErrors() const { return m_syntaxRows; }
    QVariantList ruleRows() const { return m_ruleRows; }
    int ruleCount() const { return static_cast<int>(m_set.rules.size()); }
    int problemCount() const { return static_cast<int>(m_set.problems.size() + m_syntaxRows.size()); }
    QString reloadedAt() const;

    Rules::RuleSet const& ruleSet() const { return m_set; }
    QJsonObject toJson() const { return Rules::toJson(m_set); }

    // The sleep level the rules give a tab (unset when no rule decides it). Cached.
    SleepSetting sleepRuleForTab(int tabId);
    // The label and line of the rule that decides a tab's sleep level, for the hover meter.
    QVariantMap sleepRuleInfoForTab(int tabId);
    // The same rule in words: rule "Chat apps" (rules.toml:12), or rule 3 (rules.d/x.toml:9).
    QString sleepRuleLabelForTab(int tabId);
    Rules::Target targetForTab(TabEntry const& tab) const;

    // Settings → Rules "Test a link": one row per action key.
    Q_INVOKABLE QVariantList testUrl(QString const& url) const;
    Q_INVOKABLE bool openInEditor(QString const& path = QString(), int line = 1);
    Q_INVOKABLE bool createStarterFile();
    QVariantList approvals() const;
    Q_INVOKABLE bool revokeApproval(QString const& id);
    Q_INVOKABLE void refreshTabCounts();
    Q_INVOKABLE void reloadNow();

    static QString starterTemplate();
    static QString formatDuration(qint64 ms); // "15 min", "2 h", "1 day"
    static QString actionSummary(Rules::Rule const& rule);

    // Tests and --verify-settings.
    void setDesktopOpenSuppressedForTesting(bool suppressed) { m_desktopOpenSuppressed = suppressed; }
    int desktopOpenRequests() const { return m_desktopOpenRequests; }
    QString lastOpenTarget() const { return m_lastOpenTarget; }
    QStringList lastOpenArgv() const { return m_lastOpenArgv; }
    int reloadCount() const { return m_reloadCount; }
    bool parsePending() const { return m_parsePending; }
    qint64 lastApplyMs() const { return m_lastApplyMs; } // GUI-thread time to swap the last parse in
    int cacheSize() const { return static_cast<int>(m_cache.size()); }
    QStringList watchedPaths() const { return m_watcher.files() + m_watcher.directories(); }

signals:
    // The rules themselves changed (the lifecycle engine re-applies levels).
    void rulesChanged();
    // Anything Settings → Rules shows changed (rules, problems, tab counts).
    void viewChanged();
    // "rules.toml has a problem on line 12" / "Rules fixed · 12 rules".
    void toastRequested(QString const& message, bool problem);

private:
    struct Source {
        QString path;
        QString display;
        bool dropIn { false };
    };
    struct LastGood {
        Rules::FileResult result;
        QDateTime at;
    };
    struct FileState {
        QByteArray digest;
        QDateTime loadedAt;
    };
    // What a parse needs and gives back; plain values, so it can run on a worker thread.
    struct ParseInput {
        struct File {
            QString path;
            QString display;
            QByteArray bytes;
            QString readError; // non-empty: the file couldn't be read
        };
        QVector<File> files;
        QHash<QString, Rules::FileResult> lastGood; // path -> last good copy
    };
    struct ParseOutput {
        QVector<Rules::FileResult> fileResults; // as parsed, parallel to the files
        QHash<QString, QByteArray> digests; // path -> SHA-256 of what was read
        Rules::RuleSet set; // last good copies stand in for broken files
    };
    static ParseOutput parseFiles(ParseInput const& in);
    void applyParse(QVector<Source> const& sources, ParseOutput out, QDateTime const& now);

    bool updateTabCounts();
    int sleepRuleIndexForEntry(TabEntry const& tab);
    int sleepRuleIndexForTab(int tabId); // -1 = no rule; cached in m_cache
    QString configDir() const;
    QVector<Source> collectSources() const;
    QString displayPath(QString const& path) const;
    void scheduleReload();
    void reload(bool force);
    QByteArray fingerprint() const;
    void updateWatches();
    void rebuildRows();
    void journal() const;
    QString problemSummaryForToast() const;
    QString runSettingsKey() const;

    Options m_options;
    QPointer<TabManager> m_tabManager;
    QPointer<RavelConfig> m_config;
    QVector<QMetaObject::Connection> m_conns;

    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QElapsedTimer m_pendingSince;
    quint64 m_parseGeneration { 0 };
    bool m_parsePending { false };
    qint64 m_lastApplyMs { 0 };
    bool m_forceNext { false };
    QByteArray m_lastFingerprint;
    bool m_lastEnabled { true };
    QString m_lastRunSettings;
    bool m_loadedOnce { false };

    QVector<Source> m_sources;
    QHash<QString, LastGood> m_lastGood;
    QHash<QString, FileState> m_fileStates;
    QVector<Rules::FileResult> m_fileResults; // as parsed (errors included), parallel to m_sources
    Rules::RuleSet m_set;
    QSet<QString> m_unsafeRunFiles;
    bool m_usesUrl { false };
    QDateTime m_reloadedAt;
    QHash<QString, int> m_cache; // key → rule index (-1 = no rule)
    QHash<int, int> m_tabCounts; // rule index → tabs it decides (sleep)

    QVariantList m_fileRows;
    QVariantList m_problemRows;
    QVariantList m_syntaxRows;
    QVariantList m_ruleRows;
    int m_revision { 0 };
    int m_reloadCount { 0 };
    bool m_wasBroken { false };
    QString m_lastToastSummary;

    bool m_desktopOpenSuppressed { false };
    int m_desktopOpenRequests { 0 };
    QString m_lastOpenTarget;
    QStringList m_lastOpenArgv;
};

}
