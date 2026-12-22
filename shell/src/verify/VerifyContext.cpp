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

#include <iostream>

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

// How long at least one program on this PC has been queuing for a CPU, since it started, in microseconds.
qint64 cpuPressureUs()
{
    QFile file(QStringLiteral("/proc/pressure/cpu"));
    if (!file.open(QIODevice::ReadOnly))
        return 0;
    QByteArray const some = file.readLine();
    qsizetype const at = some.indexOf("total=");
    return at < 0 ? 0 : some.mid(at + 6).trimmed().toLongLong();
}

}

void UnstarvedTimer::restart()
{
    ThreadTimes const now = threadTimes();
    m_waitedNsAtStart = now.waitedNs;
    m_ranNsAtStart = now.ranNs;
    m_pressureUsAtStart = cpuPressureUs();
    m_wall.start();
}

UnstarvedTimer::Reading UnstarvedTimer::read() const
{
    qint64 const wallMs = m_wall.elapsed();
    ThreadTimes const now = threadTimes();
    Reading r;
    r.starvedMs = (now.waitedNs - m_waitedNsAtStart) / 1000000;
    r.workedMs = (now.ranNs - m_ranNsAtStart) / 1000000;
    r.ms = qMax<qint64>(0, wallMs - r.starvedMs);
    r.waitedMs = qMax<qint64>(0, r.ms - r.workedMs);
    r.pcWasBusy = cpuPressureUs() - m_pressureUsAtStart > wallMs * 1000 / 20;
    return r;
}

TimeLimitResult checkTimeLimit(qint64 limitMs, std::function<UnstarvedTimer::Reading()> const& pass)
{
    TimeLimitResult result;
    auto measure = [&]() {
        UnstarvedTimer::Reading const r = pass();
        result.log += QStringLiteral("%1%2 ms (%3 waiting, %4 work; %5 without a CPU, PC %6)")
                          .arg(result.log.isEmpty() ? QString() : QStringLiteral(", "))
                          .arg(r.ms).arg(r.waitedMs).arg(r.workedMs).arg(r.starvedMs)
                          .arg(r.pcWasBusy ? QStringLiteral("busy") : QStringLiteral("quiet"));
        return r;
    };
    UnstarvedTimer::Reading const first = measure();
    result.ok = first.ms < limitMs;
    if (!result.ok && first.pcWasBusy && first.waitedMs < limitMs) {
        result.log += QStringLiteral(", over the limit on a busy PC, so twice more");
        bool const second = measure().ms < limitMs;
        bool const third = measure().ms < limitMs;
        result.ok = second && third;
    }
    result.log += QStringLiteral("; limit %1 ms").arg(limitMs);
    return result;
}

} // namespace Ravel
