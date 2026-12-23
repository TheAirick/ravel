#include "verify/VerifyContext.h"

#include "config/AppIconOverride.h"
#include "engine/RavelWebApplication.h"
#include "engine/RavelWebViewItem.h"
#include "model/TabManager.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QStringList>
#include <QThread>

#include <algorithm>
#include <iostream>
#include <sched.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include <utility>

namespace Ravel {

VerifyUserSnapshots VerifyUserSnapshots::capture(bool includeBrowserRoots)
{
    VerifyUserSnapshots snap;

    // Snapshot real user ~/.config/ravel before any sandbox override so --verify-settings
    // can assert zero touches to the live user configuration (RAV-33 §3.6 & §4.4).
    snap.realUserRavelConfigDir = QDir::homePath() + QStringLiteral("/.config/ravel");
    QFileInfo const realUserRavelDirBefore(snap.realUserRavelConfigDir);
    snap.realUserRavelExistedBefore = realUserRavelDirBefore.exists();
    snap.realUserRavelMtimeBefore = snap.realUserRavelExistedBefore
        ? realUserRavelDirBefore.lastModified().toMSecsSinceEpoch()
        : -1;

    snap.realUserRavelStateDir = QDir::homePath() + QStringLiteral("/.local/state/ravel");
    QFileInfo const realUserRavelStateBefore(snap.realUserRavelStateDir);
    snap.realUserStateExistedBefore = realUserRavelStateBefore.exists();
    snap.realUserStateMtimeBefore = snap.realUserStateExistedBefore
        ? realUserRavelStateBefore.lastModified().toMSecsSinceEpoch()
        : -1;

    // Snapshot real user icon & manifest paths before any sandbox override (RAV-13 §3.1, S6).
    QString const realUserDataHome = AppIconOverride::resolveXdgDataHome();
    QString const realUserStateHome = AppIconOverride::resolveXdgStateHome();
    snap.realUserHicolorDir = QDir(realUserDataHome).filePath(QStringLiteral("icons/hicolor"));
    QFileInfo const realUserHicolorBefore(snap.realUserHicolorDir);
    snap.realUserHicolorExistedBefore = realUserHicolorBefore.exists();
    snap.realUserHicolorMtimeBefore = snap.realUserHicolorExistedBefore
        ? realUserHicolorBefore.lastModified().toMSecsSinceEpoch()
        : -1;

    snap.realUserScalableIcon = QDir(realUserDataHome).filePath(QStringLiteral("icons/hicolor/scalable/apps/ravel.svg"));
    QFileInfo const realUserScalableBefore(snap.realUserScalableIcon);
    snap.realUserScalableExistedBefore = realUserScalableBefore.exists();
    snap.realUserScalableMtimeBefore = snap.realUserScalableExistedBefore
        ? realUserScalableBefore.lastModified().toMSecsSinceEpoch()
        : -1;

    snap.realUserAppIconManifest = QDir(realUserStateHome).filePath(QStringLiteral("ravel/app-icon.json"));
    QFileInfo const realUserAppIconManifestBefore(snap.realUserAppIconManifest);
    snap.realUserAppIconManifestExistedBefore = realUserAppIconManifestBefore.exists();
    snap.realUserAppIconManifestMtimeBefore = snap.realUserAppIconManifestExistedBefore
        ? realUserAppIconManifestBefore.lastModified().toMSecsSinceEpoch()
        : -1;

    snap.realUserDownloadsDir = QDir::homePath() + QStringLiteral("/Downloads");
    QFileInfo const realUserDownloadsBefore(snap.realUserDownloadsDir);
    snap.realUserDownloadsExistedBefore = realUserDownloadsBefore.exists();
    snap.realUserDownloadsMtimeBefore = snap.realUserDownloadsExistedBefore
        ? realUserDownloadsBefore.lastModified().toMSecsSinceEpoch()
        : -1;

    QString const realRuntimeBase = qEnvironmentVariable("XDG_RUNTIME_DIR").trimmed();
    snap.realUserRavelRuntimeDir = (!realRuntimeBase.isEmpty() && realRuntimeBase.startsWith(QLatin1Char('/')))
        ? QDir(realRuntimeBase).filePath(QStringLiteral("ravel"))
        : QString();
    QFileInfo const realRuntimeDirBefore(snap.realUserRavelRuntimeDir);
    snap.realRuntimeExistedBefore = !snap.realUserRavelRuntimeDir.isEmpty() && realRuntimeDirBefore.exists();
    snap.realRuntimeMtimeBefore = snap.realRuntimeExistedBefore
        ? realRuntimeDirBefore.lastModified().toMSecsSinceEpoch()
        : -1;

    // Snapshot real user browser profile roots before any sandbox override so --verify-import
    // proves zero touches to live browser profiles (RAV-44 §5 Commit 4).
    if (includeBrowserRoots) {
        QString const realHome = QDir::homePath();
        QStringList const browserRootsToWatch = {
            realHome + QStringLiteral("/.mozilla"),
            realHome + QStringLiteral("/.config/chromium"),
            realHome + QStringLiteral("/.config/net.imput.helium"),
            realHome + QStringLiteral("/.config/BraveSoftware"),
            realHome + QStringLiteral("/.config/google-chrome"),
            realHome + QStringLiteral("/.config/ardia"),
            realHome + QStringLiteral("/.local/share/ardia-gpui"),
        };
        for (QString const& p : browserRootsToWatch) {
            QFileInfo const fi(p);
            RealPathSnapshot entry;
            entry.path = p;
            entry.existed = fi.exists();
            entry.mtimeMs = entry.existed ? fi.lastModified().toMSecsSinceEpoch() : -1;
            snap.realBrowserSnapshotsBefore.append(entry);
        }
    }

    return snap;
}

RavelWebViewItem* locateActiveWebView(QObject* rootObj)
{
    if (!rootObj)
        return nullptr;
    if (auto* tabMgr = rootObj->findChild<TabManager*>(QStringLiteral("tabManager"))) {
        if (auto* active = tabMgr->activeWebView())
            return active;
    }
    return rootObj->findChild<RavelWebViewItem*>(QStringLiteral("webView"));
}

void waitForEnginePlatformFeatures()
{
    // The engine saves the probe's answer and replaces the Compositor in one call on this thread, so once
    // the file is there no replacement is still to come. A probe that fails writes nothing and replaces nothing.
    auto const& cache = WebView::Application::profile().paths().cache;
    QString const facts = QDir(QString::fromUtf8(cache.characters(), static_cast<qsizetype>(cache.length())))
                              .filePath(QStringLiteral("SystemFacts.json"));
    QElapsedTimer waited;
    waited.start();
    while (!QFileInfo::exists(facts)) {
        if (waited.elapsed() > 30000) {
            std::cerr << "ravel-shell: verify: no answer from the engine's system probe after 30 s, going on without it\n";
            return;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
}

namespace {

struct ThreadTimes {
    qint64 ranNs { 0 };
    qint64 waitedNs { 0 }; // ready to run, but other programs had the CPU
};

// Since this thread started; zeros if the kernel doesn't say.
ThreadTimes threadTimes()
{
    QFile file(QStringLiteral("/proc/thread-self/schedstat"));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QList<QByteArray> const fields = file.readAll().simplified().split(' ');
    return fields.size() >= 2 ? ThreadTimes { fields.at(0).toLongLong(), fields.at(1).toLongLong() } : ThreadTimes {};
}

// This process and all its children: Ravel with its helper processes.
QList<pid_t> ravelProcesses()
{
    QList<pid_t> found { ::getpid() };
    for (qsizetype i = 0; i < found.size(); ++i) {
        QDir const tasks(QStringLiteral("/proc/%1/task").arg(found.at(i)));
        for (QString const& task : tasks.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            QFile file(tasks.filePath(task + QStringLiteral("/children")));
            if (!file.open(QIODevice::ReadOnly))
                continue;
            for (QByteArray const& child : file.readAll().simplified().split(' ')) {
                if (pid_t const pid = child.toInt(); pid > 0 && !found.contains(pid))
                    found.append(pid);
            }
        }
    }
    return found;
}

// CPU time of all of Ravel so far, with the threads and helper processes that have ended.
qint64 ravelCpuNs()
{
    // The timers are read every few ms, and looking for the processes takes one or two.
    static QList<pid_t> processes;
    static QElapsedTimer looked;
    if (!looked.isValid() || looked.elapsed() > 100) {
        processes = ravelProcesses();
        looked.start();
    }
    qint64 ns = 0;
    for (pid_t const pid : std::as_const(processes)) {
        clockid_t clock {};
        timespec used {};
        if (::clock_getcpuclockid(pid, &clock) == 0 && ::clock_gettime(clock, &used) == 0)
            ns += used.tv_sec * 1000000000LL + used.tv_nsec;
    }
    rusage ended {};
    if (::getrusage(RUSAGE_CHILDREN, &ended) == 0)
        ns += (ended.ru_utime.tv_sec + ended.ru_stime.tv_sec) * 1000000000LL + (ended.ru_utime.tv_usec + ended.ru_stime.tv_usec) * 1000LL;
    return ns;
}

struct AllCpus {
    int count { 0 };
    qint64 usedNs { 0 };
};

// The CPUs this process may run on, and how long they have been in use by any program.
AllCpus allowedCpus()
{
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    QFile file(QStringLiteral("/proc/stat"));
    if (::sched_getaffinity(0, sizeof(allowed), &allowed) != 0 || !file.open(QIODevice::ReadOnly))
        return {};
    AllCpus all;
    qint64 ticks = 0;
    for (QByteArray const& line : file.readAll().split('\n')) {
        // cpu<n> user nice system idle iowait irq softirq steal ...; the line without <n> is the sum.
        QList<QByteArray> const fields = line.simplified().split(' ');
        bool numbered = false;
        int const cpu = fields.first().startsWith("cpu") ? fields.first().mid(3).toInt(&numbered) : 0;
        if (!numbered || cpu >= CPU_SETSIZE || !CPU_ISSET(cpu, &allowed) || fields.size() < 9)
            continue;
        ++all.count;
        for (int const field : { 1, 2, 3, 6, 7, 8 })
            ticks += fields.at(field).toLongLong();
    }
    all.usedNs = ticks * (1000000000LL / ::sysconf(_SC_CLK_TCK));
    return all;
}

}

void UnstarvedTimer::restart()
{
    m_allCpuNsAtStart = allowedCpus().usedNs;
    m_ownCpuNsAtStart = ravelCpuNs();
    ThreadTimes const now = threadTimes();
    m_waitedNsAtStart = now.waitedNs;
    m_ranNsAtStart = now.ranNs;
    m_wall.start();
}

UnstarvedTimer::Reading UnstarvedTimer::read() const
{
    qint64 const wallMs = m_wall.elapsed();
    ThreadTimes const now = threadTimes();
    qint64 const withoutCpuNs = now.waitedNs - m_waitedNsAtStart;
    AllCpus const all = allowedCpus();
    qint64 const allNs = all.usedNs - m_allCpuNsAtStart;
    qint64 const othersNs = std::clamp<qint64>(allNs - (ravelCpuNs() - m_ownCpuNsAtStart), 0, qMax<qint64>(0, allNs));
    double const othersShare = allNs > 0 ? static_cast<double>(othersNs) / static_cast<double>(allNs) : 0.0;
    Reading r;
    r.starvedMs = static_cast<qint64>(static_cast<double>(withoutCpuNs) * othersShare) / 1000000;
    r.workedMs = (now.ranNs - m_ranNsAtStart) / 1000000;
    r.ms = qMax<qint64>(0, wallMs - r.starvedMs);
    r.waitedMs = qMax<qint64>(0, r.ms - r.workedMs);
    r.pcWasBusy = othersNs / 1000000 * 2 >= wallMs * all.count;
    return r;
}

TimeLimitResult checkTimeLimit(qint64 limitMs, std::function<UnstarvedTimer::Reading()> const& pass)
{
    TimeLimitResult result;
    auto measure = [&]() {
        UnstarvedTimer::Reading const r = pass();
        result.log += QStringLiteral("%1%2 ms (%3 waiting, %4 work; %5 lost to other programs, PC %6)")
                          .arg(result.log.isEmpty() ? QString() : QStringLiteral(", "))
                          .arg(r.ms).arg(r.waitedMs).arg(r.workedMs).arg(r.starvedMs)
                          .arg(r.pcWasBusy ? QStringLiteral("busy") : QStringLiteral("quiet"));
        return r;
    };
    UnstarvedTimer::Reading const first = measure();
    result.ok = first.ms < limitMs;
    if (!result.ok && first.pcWasBusy && first.ms < 2 * limitMs) {
        result.log += QStringLiteral(", over the limit on a busy PC, so twice more");
        qint64 const second = measure().ms;
        qint64 const third = measure().ms;
        result.ok = std::min(second, third) < limitMs;
    }
    result.log += QStringLiteral("; limit %1 ms").arg(limitMs);
    return result;
}

} // namespace Ravel
