#include "lifecycle/PsiMemoryMonitor.h"

#include <QFile>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <fcntl.h>
#include <iostream>
#include <unistd.h>

namespace Ravel {

namespace {

constexpr char const* kPsiMemoryPath = "/proc/pressure/memory";

}

PsiMemoryMonitor::PsiMemoryMonitor(QObject* parent)
    : QObject(parent)
{
    m_monotonicTimer.start();
    m_psiAvailable = (::access(kPsiMemoryPath, R_OK | W_OK) == 0);
}

PsiMemoryMonitor::~PsiMemoryMonitor()
{
    disarm();
}

void PsiMemoryMonitor::setCooldownMs(int cooldownMs)
{
    m_cooldownMs = std::max(0, cooldownMs);
}

void PsiMemoryMonitor::setClockForTesting(std::function<qint64()> clockMs)
{
    m_clockForTesting = std::move(clockMs);
}

qint64 PsiMemoryMonitor::currentTimeMs() const
{
    if (m_clockForTesting)
        return m_clockForTesting();
    return m_monotonicTimer.elapsed();
}

void PsiMemoryMonitor::setPsiAvailable(bool available)
{
    if (m_psiAvailable == available)
        return;
    m_psiAvailable = available;
    emit psiAvailableChanged();
}

QByteArray PsiMemoryMonitor::formatTriggerPayload(QString const& level, int stallMs, int windowMs)
{
    QString const cleanLevel = (level == QStringLiteral("full"))
        ? QStringLiteral("full")
        : QStringLiteral("some");
    int const clampedWindowMs = std::clamp(windowMs, 500, 10000);
    int const clampedStallMs = std::clamp(stallMs, kMinStallMs, std::min(kMaxStallMs, clampedWindowMs));
    qint64 const stallUs = static_cast<qint64>(clampedStallMs) * 1000;
    qint64 const windowUs = static_cast<qint64>(clampedWindowMs) * 1000;

    QByteArray payload = QStringLiteral("%1 %2 %3").arg(cleanLevel).arg(stallUs).arg(windowUs).toLatin1();
    payload.append('\0');
    return payload;
}

double PsiMemoryMonitor::parseSomeAvg10(QByteArray const& pressureContent)
{
    return parseAvg10(pressureContent, QByteArrayLiteral("some"));
}

double PsiMemoryMonitor::parseFullAvg10(QByteArray const& pressureContent)
{
    return parseAvg10(pressureContent, QByteArrayLiteral("full"));
}

bool PsiMemoryMonitor::parseMemInfo(QByteArray const& meminfo, quint64& availableBytes, quint64& totalBytes)
{
    quint64 swapFree = 0;
    quint64 swapTotal = 0;
    return parseMemInfo(meminfo, availableBytes, totalBytes, swapFree, swapTotal);
}

bool PsiMemoryMonitor::parseMemInfo(
    QByteArray const& meminfo,
    quint64& availableBytes,
    quint64& totalBytes,
    quint64& swapFreeBytes,
    quint64& swapTotalBytes)
{
    availableBytes = 0;
    totalBytes = 0;
    swapFreeBytes = 0;
    swapTotalBytes = 0;
    bool haveTotal = false;
    bool haveAvailable = false;
    bool haveSwapTotal = false;
    bool haveSwapFree = false;
    for (QByteArray const& rawLine : meminfo.split('\n')) {
        QList<QByteArray> const parts = rawLine.simplified().split(' ');
        if (parts.size() < 2)
            continue;
        bool ok = false;
        quint64 const kb = parts.at(1).toULongLong(&ok);
        if (!ok)
            continue;
        if (parts.at(0) == "MemTotal:") {
            totalBytes = kb * 1024;
            haveTotal = true;
        } else if (parts.at(0) == "MemAvailable:") {
            availableBytes = kb * 1024;
            haveAvailable = true;
        } else if (parts.at(0) == "SwapTotal:") {
            swapTotalBytes = kb * 1024;
            haveSwapTotal = true;
        } else if (parts.at(0) == "SwapFree:") {
            swapFreeBytes = kb * 1024;
            haveSwapFree = true;
        }
    }
    if (!haveAvailable)
        availableBytes = totalBytes;
    if (haveSwapTotal && !haveSwapFree)
        swapFreeBytes = swapTotalBytes;
    return haveTotal;
}

PressureSample PsiMemoryMonitor::sample() const
{
    if (m_sampleForTesting)
        return m_sampleForTesting();
    PressureSample out;
    QFile psi(QString::fromLatin1(kPsiMemoryPath));
    if (psi.open(QIODevice::ReadOnly)) {
        QByteArray const content = psi.read(512);
        out.someAvg10 = parseSomeAvg10(content);
        out.fullAvg10 = parseFullAvg10(content);
    }
    QFile meminfo(QStringLiteral("/proc/meminfo"));
    if (meminfo.open(QIODevice::ReadOnly))
        parseMemInfo(meminfo.read(8192), out.memAvailableBytes, out.memTotalBytes, out.swapFreeBytes, out.swapTotalBytes);
    return out;
}

void PsiMemoryMonitor::setSampleProviderForTesting(std::function<PressureSample()> provider)
{
    m_sampleForTesting = std::move(provider);
}

double PsiMemoryMonitor::parseAvg10(QByteArray const& pressureContent, QByteArray const& kind)
{
    QList<QByteArray> const lines = pressureContent.split('\n');
    for (QByteArray const& rawLine : lines) {
        QByteArray const line = rawLine.trimmed();
        if (!line.startsWith(kind + ' '))
            continue;
        QList<QByteArray> const parts = line.split(' ');
        for (QByteArray const& token : parts) {
            if (token.startsWith("avg10=")) {
                bool ok = false;
                double const val = token.mid(6).toDouble(&ok);
                if (ok && std::isfinite(val))
                    return val;
            }
        }
    }
    return 0.0;
}

double PsiMemoryMonitor::readCurrentSomeAvg10() const
{
    if (m_fd >= 0) {
        char buf[512];
        ssize_t const n = ::pread(m_fd, buf, sizeof(buf) - 1, 0);
        if (n > 0) {
            buf[n] = '\0';
            return parseSomeAvg10(QByteArray(buf, static_cast<qsizetype>(n)));
        }
    }
    QFile f(QString::fromLatin1(kPsiMemoryPath));
    if (!f.open(QIODevice::ReadOnly))
        return 0.0;
    return parseSomeAvg10(f.read(512));
}

void PsiMemoryMonitor::disarm()
{
    if (m_notifier) {
        m_notifier->setEnabled(false);
        delete m_notifier;
        m_notifier = nullptr;
    }
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
    m_armedWindowMs = 0;
}

void PsiMemoryMonitor::configure(bool enabled, QString const& level, int stallMs)
{
    QString const cleanLevel = (level == QStringLiteral("full"))
        ? QStringLiteral("full")
        : QStringLiteral("some");
    int const clampedStall = std::clamp(stallMs, kMinStallMs, kMaxStallMs);

    if (m_enabled == enabled && m_level == cleanLevel && m_stallMs == clampedStall && (!enabled || isArmed()))
        return;

    m_enabled = enabled;
    m_level = cleanLevel;
    m_stallMs = clampedStall;
    disarm();

    if (!enabled) {
        setPsiAvailable(::access(kPsiMemoryPath, R_OK | W_OK) == 0);
        return;
    }

    int const fd = ::open(kPsiMemoryPath, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        setPsiAvailable(false);
        return;
    }

    int armedWindow = kDefaultWindowMs;
    QByteArray trigger = formatTriggerPayload(m_level, m_stallMs, armedWindow);
    ssize_t written = ::write(fd, trigger.constData(), static_cast<size_t>(trigger.size()));
    if (written != static_cast<ssize_t>(trigger.size()) && errno == EINVAL) {
        // Linux >= 6.1 requires unprivileged PSI triggers to use a window that is a multiple of 2s (2000000 us).
        armedWindow = kUnprivilegedWindowMs;
        trigger = formatTriggerPayload(m_level, m_stallMs, armedWindow);
        written = ::write(fd, trigger.constData(), static_cast<size_t>(trigger.size()));
    }
    if (written != static_cast<ssize_t>(trigger.size())) {
        int const savedErr = errno;
        ::close(fd);
        setPsiAvailable(false);
        std::cerr << "ravel-shell: unable to arm /proc/pressure/memory PSI trigger (errno="
                  << savedErr << "); PSI discard unavailable\n";
        return;
    }

    m_fd = fd;
    m_armedWindowMs = armedWindow;
    m_notifier = new QSocketNotifier(m_fd, QSocketNotifier::Exception, this);
    connect(m_notifier, &QSocketNotifier::activated, this, [this]() {
        onPsiSocketActivated();
    });
    setPsiAvailable(true);
}

void PsiMemoryMonitor::onPsiSocketActivated()
{
    if (m_sampleForTesting)
        return; // made-up memory: this PC's own stalls don't count
    qint64 const now = currentTimeMs();
    if (m_lastTriggerMs >= 0 && (now - m_lastTriggerMs) < m_cooldownMs)
        return;
    m_lastTriggerMs = now;
    double const avg10 = readCurrentSomeAvg10();
    emit memoryPressureTriggered(m_level, avg10);
}

bool PsiMemoryMonitor::simulateMemoryPressureForTesting(double avg10, bool bypassCooldown)
{
    qint64 const now = currentTimeMs();
    if (!bypassCooldown && m_lastTriggerMs >= 0 && (now - m_lastTriggerMs) < m_cooldownMs)
        return false;
    m_lastTriggerMs = now;
    emit memoryPressureTriggered(m_level, avg10);
    return true;
}

}
