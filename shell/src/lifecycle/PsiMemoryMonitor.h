#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QSocketNotifier>
#include <QString>

#include <functional>

namespace Ravel {

// Zero-CPU Linux PSI (/proc/pressure/memory) monitor using POLLPRI (QSocketNotifier::Exception).
// Arms a kernel stall trigger ("<some|full> <stall_us> 1000000\0") and emits
// memoryPressureTriggered(level, avg10) with a configurable cooldown so background tabs
// are discarded calmly one by one under real memory pressure.
class PsiMemoryMonitor : public QObject {
    Q_OBJECT

public:
    static constexpr int kDefaultWindowMs = 1000;
    static constexpr int kUnprivilegedWindowMs = 2000;
    static constexpr int kDefaultCooldownMs = 5000;
    static constexpr int kMinStallMs = 20;
    static constexpr int kMaxStallMs = 500;

    explicit PsiMemoryMonitor(QObject* parent = nullptr);
    ~PsiMemoryMonitor() override;

    bool psiAvailable() const { return m_psiAvailable; }
    bool isArmed() const { return m_fd >= 0 && m_notifier != nullptr; }
    QString level() const { return m_level; }
    int stallMs() const { return m_stallMs; }
    int armedWindowMs() const { return m_armedWindowMs; }
    int cooldownMs() const { return m_cooldownMs; }
    void setCooldownMs(int cooldownMs);

    void configure(bool enabled, QString const& level, int stallMs);
    void disarm();

    // Pure testable helpers
    static QByteArray formatTriggerPayload(QString const& level, int stallMs, int windowMs = kDefaultWindowMs);
    static double parseSomeAvg10(QByteArray const& pressureContent);
    double readCurrentSomeAvg10() const;

    // Testing hooks
    void setClockForTesting(std::function<qint64()> clockMs);
    bool simulateMemoryPressureForTesting(double avg10 = 25.0, bool bypassCooldown = false);

signals:
    void psiAvailableChanged();
    void memoryPressureTriggered(QString const& level, double avg10);

private:
    void onPsiSocketActivated();
    qint64 currentTimeMs() const;
    void setPsiAvailable(bool available);

    int m_fd { -1 };
    QSocketNotifier* m_notifier { nullptr };
    bool m_psiAvailable { false };
    bool m_enabled { false };
    QString m_level { QStringLiteral("some") };
    int m_stallMs { 100 };
    int m_armedWindowMs { 0 };
    int m_cooldownMs { kDefaultCooldownMs };
    QElapsedTimer m_monotonicTimer;
    qint64 m_lastTriggerMs { -1 };
    std::function<qint64()> m_clockForTesting;
};

}
