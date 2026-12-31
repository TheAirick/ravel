#pragma once

#include "WorkerGroup.h"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>

#include <functional>
#include <optional>
#include <sys/types.h>

namespace Ravel {

class TabLifecycleManager;

// RAV-48 step 4 (design §2.8): what a tab really uses, never RSS.
//
//   tab memory = Σ over the tab's processes P of (Private_Clean + Private_Dirty)(P) / k(P)
//
// where k(P) is the number of tabs (and other web views, such as Peek) with pages in P, so shared
// renderers are split evenly and the rows add up to the real total. Compressed memory is SwapPss,
// split the same way. Values come from /proc/<pid>/smaps_rollup, read on a worker thread.
//
// Nothing is sampled while no one is looking: a sample runs only while at least one viewer (the
// tab hover card, the Settings → Performance page) is registered, at most every 2 s, and results
// are cached for 2 s.
class TabMemorySampler : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    Q_PROPERTY(int revision READ revision NOTIFY sampled)
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    Q_PROPERTY(int sampleCount READ sampleCount NOTIFY sampled)
    Q_PROPERTY(QVariantMap totals READ totals NOTIFY sampled)

public:
    static constexpr int kIntervalMs = 2000;
    static constexpr int kCacheMs = 2000;
    // "Notable" CPU (Erik's Q5 answer): more than about 5% of one core, averaged over a few seconds.
    static constexpr double kNotableCpuPercent = 5.0;

    struct ProcMemory {
        quint64 privateClean { 0 };
        quint64 privateDirty { 0 };
        quint64 swapPss { 0 };
        quint64 rss { 0 };
        quint64 privateBytes() const { return privateClean + privateDirty; }
    };

    // The figures for one tab (bytes, after the fair split).
    struct TabFigures {
        quint64 privateBytes { 0 };
        quint64 swapBytes { 0 };
        double cpuPercent { -1.0 }; // < 0 = not known yet (needs two samples)
    };

    struct Result {
        QHash<int, TabFigures> tabs; // only tab ids (< kFirstNonTabViewId)
        quint64 tabsBytes { 0 };
        quint64 tabsSwapBytes { 0 };
        quint64 otherViewsBytes { 0 }; // Peek and other web views that aren't tabs
        quint64 helpersBytes { 0 }; // GPU, network, image, audio, ... (shell descendants, no tab)
        quint64 spareBytes { 0 }; // the spare page process upstream keeps ready
        quint64 shellBytes { 0 }; // Ravel itself
        quint64 nonTabSwapBytes { 0 };
        quint64 totalBytes { 0 };
        quint64 totalSwapBytes { 0 };
        double zramRatio { 0.0 }; // compr / orig of zram swap; 0 = unknown
        bool swapOnDisk { false };
        qint64 sampledAtMs { 0 };
        QHash<pid_t, quint64> cpuTicks; // utime + stime per pid, for the next CPU figure
        qint64 monotonicNs { 0 };
    };

    struct Request {
        QString procRoot { QStringLiteral("/proc") };
        QString sysBlockRoot { QStringLiteral("/sys/block") };
        QString swapsPath { QStringLiteral("/proc/swaps") };
        pid_t shellPid { 0 };
        // Left out of every sum: the freezer's placeholders, which share the shell's memory and so
        // would each count it again (CgroupFreezer::placeholderPids).
        QSet<pid_t> excludePids;
        QHash<int, QSet<pid_t>> viewPids; // tab ids and non-tab view ids (>= kFirstNonTabViewId)
        int firstNonTabViewId { 1000000000 };
        QHash<pid_t, quint64> previousCpuTicks;
        qint64 previousMonotonicNs { 0 };
        long clockTicksPerSecond { 100 };
    };

    // No default constructor: Qt 6 would build a QML_SINGLETON from it instead of calling create(),
    // and QML would then use a second sampler that C++ (and the verify) never sees.
    explicit TabMemorySampler(bool standaloneForTesting, QObject* parent = nullptr);
    ~TabMemorySampler() override;

    static TabMemorySampler* instance();
    static TabMemorySampler* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);

    // Pure helpers (also used by the tests and `ravel status`'s spec).
    static std::optional<ProcMemory> parseSmapsRollup(QByteArray const& text);
    static std::optional<ProcMemory> readSmapsRollup(QString const& path);
    // utime + stime from /proc/<pid>/stat, and its parent pid.
    static bool parseStat(QByteArray const& text, pid_t& ppid, quint64& cpuTicks, QByteArray& comm);
    static bool isRendererComm(QByteArray const& comm);
    // Whether two processes share one address space (kcmp KCMP_VM): a placeholder and the shell.
    static bool sharesMemoryWith(pid_t a, pid_t b);
    static Result sample(Request const& request);

    // Visibility gating: the hover card and the Performance page register while they are shown.
    Q_INVOKABLE void addViewer(QString const& who);
    Q_INVOKABLE void removeViewer(QString const& who);
    // A viewer name no other viewer has ("performance:3"). Every hover card and Performance page
    // registers under its own, so hiding one never stops another's samples (two windows, Peek).
    Q_INVOKABLE QString newViewerKey(QString const& prefix) { return QStringLiteral("%1:%2").arg(prefix).arg(++m_nextViewerKey); }
    Q_INVOKABLE bool hasViewer(QString const& who) const { return m_viewers.contains(who); }
    QStringList viewers() const { return QStringList(m_viewers.cbegin(), m_viewers.cend()); }
    // {known, privateBytes, swapBytes, cpuPercent, cpuNotable, text ("142 MB")}
    Q_INVOKABLE QVariantMap tabMemory(int tabId) const;
    qint64 privateBytes(int tabId) const { return static_cast<qint64>(m_result.tabs.value(tabId).privateBytes); }
    // "142 MB" / "1.4 GB" / "0 MB"
    Q_INVOKABLE static QString formatBytes(qint64 bytes);
    // Asks for a sample now if the cache is older than kCacheMs (only while someone is looking).
    Q_INVOKABLE void requestSample();

    int revision() const { return m_revision; }
    bool active() const { return !m_viewers.isEmpty(); }
    int sampleCount() const { return m_sampleCount; }
    QVariantMap totals() const;
    Result const& lastResult() const { return m_result; }
    bool sampleInFlight() const { return m_inFlight; }

    void bind(TabLifecycleManager* lifecycle);
    // Tests: a fake /proc tree and a fake view → pids map; the shell pid to account for.
    void setSourceForTesting(QString procRoot, std::function<QHash<int, QSet<pid_t>>()> viewPids, pid_t shellPid);
    // Tests: run sampling on the calling thread (no worker), so results arrive synchronously.
    void setSynchronousForTesting(bool synchronous) { m_synchronous = synchronous; }

signals:
    void sampled();
    void activeChanged();

private:
    WorkerGroup m_workers { this };
    Request buildRequest() const;
    void startSample();
    void applyResult(Result result);

    QPointer<TabLifecycleManager> m_lifecycle;
    QSet<QString> m_viewers;
    int m_nextViewerKey { 0 };
    QTimer m_timer;
    Result m_result;
    // CPU per tab over the last two intervals, for "notable" (a few seconds, not one blip).
    QHash<int, double> m_prevCpuPercent;
    bool m_inFlight { false };
    bool m_synchronous { false };
    int m_revision { 0 };
    int m_sampleCount { 0 };
    QString m_procRootForTesting;
    std::function<QHash<int, QSet<pid_t>>()> m_viewPidsForTesting;
    pid_t m_shellPidForTesting { 0 };
};

}
