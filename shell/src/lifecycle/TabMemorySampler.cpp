#include "lifecycle/TabMemorySampler.h"

#include "lifecycle/CgroupFreezer.h"
#include "lifecycle/TabLifecycleManager.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QMetaObject>
#include <QThreadPool>

#include <cmath>
#include <linux/kcmp.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace Ravel {

namespace {

TabMemorySampler* g_instance = nullptr;

QByteArray readSmallFile(QString const& path, qint64 maxBytes = 64 * 1024)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.read(maxBytes);
}

qint64 monotonicNowNs()
{
    timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<qint64>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

}

TabMemorySampler::TabMemorySampler(bool standaloneForTesting, QObject* parent)
    : QObject(parent)
{
    m_timer.setInterval(kIntervalMs);
    m_timer.setSingleShot(false);
    connect(&m_timer, &QTimer::timeout, this, &TabMemorySampler::startSample);
    if (!standaloneForTesting && !g_instance)
        g_instance = this;
}

TabMemorySampler::~TabMemorySampler()
{
    if (g_instance == this)
        g_instance = nullptr;
}

TabMemorySampler* TabMemorySampler::instance()
{
    if (!g_instance) {
        g_instance = new TabMemorySampler(false);
        g_instance->bind(TabLifecycleManager::instance());
    }
    return g_instance;
}

TabMemorySampler* TabMemorySampler::create(QQmlEngine* qmlEngine, QJSEngine* jsEngine)
{
    Q_UNUSED(qmlEngine);
    Q_UNUSED(jsEngine);
    auto* s = instance();
    QJSEngine::setObjectOwnership(s, QJSEngine::CppOwnership);
    return s;
}

std::optional<TabMemorySampler::ProcMemory> TabMemorySampler::parseSmapsRollup(QByteArray const& text)
{
    if (text.isEmpty())
        return std::nullopt;
    ProcMemory out;
    bool sawPrivate = false;
    for (QByteArray const& rawLine : text.split('\n')) {
        int const colon = rawLine.indexOf(':');
        if (colon <= 0)
            continue;
        QByteArray const key = rawLine.left(colon).trimmed();
        QByteArray rest = rawLine.mid(colon + 1).trimmed();
        // "<number> kB"
        int const sp = rest.indexOf(' ');
        if (sp > 0)
            rest = rest.left(sp);
        bool ok = false;
        quint64 const kb = rest.toULongLong(&ok);
        if (!ok)
            continue;
        quint64 const bytes = kb * 1024ULL;
        if (key == "Private_Clean") {
            out.privateClean = bytes;
            sawPrivate = true;
        } else if (key == "Private_Dirty") {
            out.privateDirty = bytes;
            sawPrivate = true;
        } else if (key == "SwapPss") {
            out.swapPss = bytes;
        } else if (key == "Rss") {
            out.rss = bytes;
        } else if (key == "Pss") {
            out.pss = bytes;
        }
    }
    if (!sawPrivate)
        return std::nullopt;
    return out;
}

std::optional<TabMemorySampler::ProcMemory> TabMemorySampler::readSmapsRollup(QString const& path)
{
    return parseSmapsRollup(readSmallFile(path));
}

bool TabMemorySampler::parseStat(QByteArray const& text, pid_t& ppid, quint64& cpuTicks, QByteArray& comm)
{
    // "<pid> (<comm>) <state> <ppid> ... utime(14) stime(15)". comm may hold spaces and ')'.
    int const open = text.indexOf('(');
    int const close = text.lastIndexOf(')');
    if (open < 0 || close <= open)
        return false;
    comm = text.mid(open + 1, close - open - 1);
    QList<QByteArray> const fields = text.mid(close + 2).trimmed().split(' ');
    // fields[0] = state (field 3), fields[1] = ppid (4), fields[11] = utime (14), fields[12] = stime (15)
    if (fields.size() < 13)
        return false;
    bool okP = false, okU = false, okS = false;
    ppid = static_cast<pid_t>(fields.at(1).toLongLong(&okP));
    quint64 const utime = fields.at(11).toULongLong(&okU);
    quint64 const stime = fields.at(12).toULongLong(&okS);
    if (!okP || !okU || !okS)
        return false;
    cpuTicks = utime + stime;
    return true;
}

bool TabMemorySampler::sharesMemoryWith(pid_t a, pid_t b)
{
    // 0: same address space. -1 (no kcmp in this kernel, or not allowed): assume not.
    return a > 0 && b > 0 && ::syscall(SYS_kcmp, a, b, KCMP_VM, 0, 0) == 0;
}

bool TabMemorySampler::isRendererComm(QByteArray const& comm)
{
    QByteArray const c = comm.trimmed();
    return c == "WebContent" || c.startsWith("ladybird-render") || c.startsWith(".ladybird-rende")
        || c.startsWith("ladybird-webcon") || c.startsWith(".ladybird-webco");
}

TabMemorySampler::Result TabMemorySampler::sample(Request const& req)
{
    Result out;
    out.monotonicNs = monotonicNowNs();
    out.sampledAtMs = QDateTime::currentMSecsSinceEpoch();

    // 1. Every process below the shell (the shell's helpers and renderers), from /proc/*/stat.
    struct StatInfo {
        pid_t ppid { 0 };
        quint64 ticks { 0 };
        QByteArray comm;
    };
    QHash<pid_t, StatInfo> stats;
    QDir procDir(req.procRoot);
    for (QString const& name : procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool ok = false;
        pid_t const pid = static_cast<pid_t>(name.toLongLong(&ok));
        if (!ok || pid <= 0)
            continue;
        StatInfo info;
        if (!parseStat(readSmallFile(req.procRoot + QLatin1Char('/') + name + QStringLiteral("/stat"), 4096), info.ppid, info.ticks, info.comm))
            continue;
        stats.insert(pid, info);
    }
    QHash<pid_t, QVector<pid_t>> children;
    for (auto it = stats.constBegin(); it != stats.constEnd(); ++it)
        children[it.value().ppid].append(it.key());
    QSet<pid_t> descendants;
    // A placeholder started after the request was built is not in excludePids yet: on the real /proc
    // the kernel says which children share the shell's memory.
    bool const realProc = req.procRoot == QStringLiteral("/proc");
    if (req.shellPid > 0) {
        QVector<pid_t> queue { req.shellPid };
        while (!queue.isEmpty() && descendants.size() < 4096) {
            pid_t const p = queue.takeLast();
            for (pid_t c : children.value(p)) {
                if (!descendants.contains(c) && !req.excludePids.contains(c) && !(realProc && sharesMemoryWith(req.shellPid, c))) {
                    descendants.insert(c);
                    queue.append(c);
                }
            }
        }
    }

    // 2. k(P): how many views (tabs and other web views) have pages in each process.
    QHash<pid_t, int> sharers;
    for (auto it = req.viewPids.constBegin(); it != req.viewPids.constEnd(); ++it) {
        for (pid_t p : it.value())
            sharers[p] += 1;
    }

    // 3. One smaps_rollup read per process we account for.
    QSet<pid_t> wanted = descendants;
    for (auto it = sharers.constBegin(); it != sharers.constEnd(); ++it)
        wanted.insert(it.key());
    if (req.shellPid > 0)
        wanted.insert(req.shellPid);
    QHash<pid_t, ProcMemory> mem;
    for (pid_t p : wanted) {
        if (auto m = readSmapsRollup(QStringLiteral("%1/%2/smaps_rollup").arg(req.procRoot).arg(p)))
            mem.insert(p, *m);
        if (stats.contains(p))
            out.cpuTicks.insert(p, stats.value(p).ticks);
    }

    double const dtSec = (req.previousMonotonicNs > 0 && out.monotonicNs > req.previousMonotonicNs)
        ? static_cast<double>(out.monotonicNs - req.previousMonotonicNs) / 1e9
        : 0.0;
    auto cpuPercentOf = [&](pid_t p) -> double {
        if (dtSec <= 0.05 || !req.previousCpuTicks.contains(p) || !out.cpuTicks.contains(p))
            return -1.0;
        quint64 const now = out.cpuTicks.value(p);
        quint64 const before = req.previousCpuTicks.value(p);
        if (now < before)
            return -1.0;
        return 100.0 * static_cast<double>(now - before) / (static_cast<double>(std::max(1L, req.clockTicksPerSecond)) * dtSec);
    };

    // 4. The fair split.
    for (auto it = req.viewPids.constBegin(); it != req.viewPids.constEnd(); ++it) {
        int const viewId = it.key();
        bool const isTab = viewId < req.firstNonTabViewId;
        TabFigures fig;
        double cpu = 0.0;
        bool cpuKnown = !it.value().isEmpty();
        for (pid_t p : it.value()) {
            int const k = std::max(1, sharers.value(p, 1));
            if (!mem.contains(p))
                continue;
            ProcMemory const& m = mem.value(p);
            fig.privateBytes += m.privateBytes() / static_cast<quint64>(k);
            fig.swapBytes += m.swapPss / static_cast<quint64>(k);
            fig.processCount += 1;
            double const c = cpuPercentOf(p);
            if (c < 0.0)
                cpuKnown = false;
            else
                cpu += c / k;
        }
        fig.cpuPercent = cpuKnown ? cpu : -1.0;
        if (isTab) {
            out.tabs.insert(viewId, fig);
            out.tabsBytes += fig.privateBytes;
            out.tabsSwapBytes += fig.swapBytes;
        } else {
            out.otherViewsBytes += fig.privateBytes;
            out.nonTabSwapBytes += fig.swapBytes;
        }
    }

    // 5. What isn't a tab: the shell, the spare renderer, every other helper.
    for (auto it = mem.constBegin(); it != mem.constEnd(); ++it) {
        pid_t const p = it.key();
        if (sharers.contains(p))
            continue;
        ProcMemory const& m = it.value();
        if (p == req.shellPid) {
            out.shellBytes += m.privateBytes();
        } else if (isRendererComm(stats.value(p).comm)) {
            out.spareBytes += m.privateBytes();
        } else {
            out.helpersBytes += m.privateBytes();
        }
        out.nonTabSwapBytes += m.swapPss;
    }
    out.helpersBytes += out.otherViewsBytes;
    out.totalBytes = out.tabsBytes + out.helpersBytes + out.spareBytes + out.shellBytes;
    out.totalSwapBytes = out.tabsSwapBytes + out.nonTabSwapBytes;

    // 6. What compressed memory really costs: zram's compression ratio, or "on disk".
    quint64 origSum = 0, comprSum = 0;
    QDir blockDir(req.sysBlockRoot);
    for (QString const& dev : blockDir.entryList({ QStringLiteral("zram*") }, QDir::Dirs | QDir::NoDotAndDotDot | QDir::System)) {
        QList<QByteArray> const f = readSmallFile(req.sysBlockRoot + QLatin1Char('/') + dev + QStringLiteral("/mm_stat"), 1024)
                                        .simplified()
                                        .split(' ');
        if (f.size() >= 2) {
            origSum += f.at(0).toULongLong();
            comprSum += f.at(1).toULongLong();
        }
    }
    if (origSum > 0)
        out.zramRatio = static_cast<double>(comprSum) / static_cast<double>(origSum);
    QByteArray const swaps = readSmallFile(req.swapsPath, 16 * 1024);
    for (QByteArray const& line : swaps.split('\n').mid(1)) {
        QByteArray const dev = line.simplified().split(' ').value(0);
        if (!dev.isEmpty() && !dev.contains("zram"))
            out.swapOnDisk = true;
    }
    return out;
}

TabMemorySampler::Request TabMemorySampler::buildRequest() const
{
    Request req;
    req.clockTicksPerSecond = sysconf(_SC_CLK_TCK);
    req.firstNonTabViewId = CgroupFreezer::kFirstNonTabViewId;
    req.previousCpuTicks = m_result.cpuTicks;
    req.previousMonotonicNs = m_result.monotonicNs;
    if (m_viewPidsForTesting) {
        req.procRoot = m_procRootForTesting;
        req.viewPids = m_viewPidsForTesting();
        req.shellPid = m_shellPidForTesting;
        return req;
    }
    req.shellPid = getpid();
    if (m_lifecycle) {
        req.viewPids = m_lifecycle->freezer().allViewPids();
        req.excludePids = m_lifecycle->freezer().placeholderPids();
    }
    return req;
}

void TabMemorySampler::startSample()
{
    if (m_viewers.isEmpty()) {
        m_timer.stop();
        return;
    }
    if (m_inFlight)
        return;
    m_inFlight = true;
    m_lastSampleStartMs = QDateTime::currentMSecsSinceEpoch();
    Request req = buildRequest();
    if (m_synchronous) {
        applyResult(sample(req));
        return;
    }
    QPointer<TabMemorySampler> self(this);
    QThreadPool::globalInstance()->start([self, req]() {
        Result r = sample(req);
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, r = std::move(r)]() mutable {
            if (self)
                self->applyResult(std::move(r));
        }, Qt::QueuedConnection);
    });
}

void TabMemorySampler::applyResult(Result result)
{
    m_inFlight = false;
    QHash<int, double> cpuNow;
    for (auto it = result.tabs.constBegin(); it != result.tabs.constEnd(); ++it)
        cpuNow.insert(it.key(), it.value().cpuPercent);
    // Keep the previous interval's CPU so "notable" means a few seconds, not one blip.
    QHash<int, double> prev;
    for (auto it = m_result.tabs.constBegin(); it != m_result.tabs.constEnd(); ++it)
        prev.insert(it.key(), it.value().cpuPercent);
    m_prevCpuPercent = prev;
    m_result = std::move(result);
    ++m_sampleCount;
    ++m_revision;
    emit sampled();
}

void TabMemorySampler::addViewer(QString const& who)
{
    bool const wasActive = active();
    m_viewers.insert(who);
    if (!wasActive) {
        emit activeChanged();
        m_timer.start();
    }
    requestSample();
}

void TabMemorySampler::removeViewer(QString const& who)
{
    if (!m_viewers.remove(who))
        return;
    if (m_viewers.isEmpty()) {
        m_timer.stop();
        emit activeChanged();
    }
}

void TabMemorySampler::requestSample()
{
    if (m_viewers.isEmpty())
        return;
    qint64 const now = QDateTime::currentMSecsSinceEpoch();
    if (m_sampleCount > 0 && now - m_result.sampledAtMs < kCacheMs)
        return;
    if (now - m_lastSampleStartMs < kCacheMs && m_inFlight)
        return;
    startSample();
}

QString TabMemorySampler::formatBytes(qint64 bytes)
{
    double const mb = static_cast<double>(std::max<qint64>(0, bytes)) / (1024.0 * 1024.0);
    if (mb >= 1024.0)
        return QStringLiteral("%1 GB").arg(mb / 1024.0, 0, 'f', mb >= 10240.0 ? 0 : 1);
    return QStringLiteral("%1 MB").arg(static_cast<qint64>(std::llround(mb)));
}

QVariantMap TabMemorySampler::tabMemory(int tabId) const
{
    QVariantMap out;
    bool const known = m_sampleCount > 0 && m_result.tabs.contains(tabId);
    TabFigures const fig = m_result.tabs.value(tabId);
    double const prev = m_prevCpuPercent.value(tabId, -1.0);
    bool const notable = fig.cpuPercent > kNotableCpuPercent && prev > kNotableCpuPercent;
    out.insert(QStringLiteral("known"), known);
    out.insert(QStringLiteral("privateBytes"), static_cast<qint64>(fig.privateBytes));
    out.insert(QStringLiteral("swapBytes"), static_cast<qint64>(fig.swapBytes));
    out.insert(QStringLiteral("cpuPercent"), fig.cpuPercent);
    out.insert(QStringLiteral("cpuNotable"), notable);
    out.insert(QStringLiteral("cpuText"), notable ? QStringLiteral("%1% CPU").arg(std::lround((fig.cpuPercent + prev) / 2.0)) : QString());
    out.insert(QStringLiteral("text"), formatBytes(static_cast<qint64>(fig.privateBytes)));
    double const ratio = m_result.zramRatio;
    QString swapText;
    if (fig.swapBytes > 0) {
        swapText = m_result.swapOnDisk && ratio <= 0.0
            ? QStringLiteral("+ %1 on disk").arg(formatBytes(static_cast<qint64>(fig.swapBytes)))
            : QStringLiteral("+ %1 compressed (≈ %2 of RAM)")
                  .arg(formatBytes(static_cast<qint64>(fig.swapBytes)),
                      formatBytes(static_cast<qint64>(static_cast<double>(fig.swapBytes) * (ratio > 0.0 ? ratio : 0.33))));
    }
    out.insert(QStringLiteral("swapText"), swapText);
    return out;
}

QVariantMap TabMemorySampler::totals() const
{
    QVariantMap out;
    Result const& r = m_result;
    double const ratio = r.zramRatio > 0.0 ? r.zramRatio : 0.33;
    auto b = [](quint64 v) { return static_cast<qint64>(v); };
    out.insert(QStringLiteral("known"), m_sampleCount > 0);
    out.insert(QStringLiteral("tabsBytes"), b(r.tabsBytes));
    out.insert(QStringLiteral("compressedBytes"), b(r.totalSwapBytes));
    out.insert(QStringLiteral("compressedRamBytes"), static_cast<qint64>(static_cast<double>(r.totalSwapBytes) * ratio));
    out.insert(QStringLiteral("swapOnDisk"), r.swapOnDisk && r.zramRatio <= 0.0);
    out.insert(QStringLiteral("helpersBytes"), b(r.helpersBytes));
    out.insert(QStringLiteral("spareBytes"), b(r.spareBytes));
    out.insert(QStringLiteral("shellBytes"), b(r.shellBytes));
    out.insert(QStringLiteral("nonTabBytes"), b(r.helpersBytes + r.spareBytes + r.shellBytes));
    out.insert(QStringLiteral("totalBytes"), b(r.totalBytes));
    out.insert(QStringLiteral("sampledAtMs"), r.sampledAtMs);
    return out;
}

void TabMemorySampler::bind(TabLifecycleManager* lifecycle)
{
    m_lifecycle = lifecycle;
}

void TabMemorySampler::setSourceForTesting(QString procRoot, std::function<QHash<int, QSet<pid_t>>()> viewPids, pid_t shellPid)
{
    m_procRootForTesting = std::move(procRoot);
    m_viewPidsForTesting = std::move(viewPids);
    m_shellPidForTesting = shellPid;
}

}
