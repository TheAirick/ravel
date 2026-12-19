#pragma once

#include <QAnimationDriver>
#include <QElapsedTimer>

namespace Ravel {

// RAV-53 §5.2: an animation clock the motion harness moves by hand.
//
// Fixed mode (--record-motion, curve checks, --verify-motion budgets): every step() moves the
// clock exactly `stepMs` (1000 / 120 ms by default), so every run produces identical frames.
// Real mode (optional): every step() moves the clock to the real elapsed time.
//
// Either way animations only advance when the harness calls step(); install() it after the
// window exists and uninstall() it when done.
class FixedStepAnimationDriver : public QAnimationDriver {
    Q_OBJECT

public:
    explicit FixedStepAnimationDriver(QObject* parent = nullptr);

    void setRealTime(bool realTime);
    bool realTime() const { return m_realTime; }
    void setStepMs(double stepMs) { m_stepMs = stepMs; }
    double stepMs() const { return m_stepMs; }

    // Moves the clock (one fixed step, or to "now") and ticks every running animation.
    void step();

    // The harness's own clock in ms (monotonic across driver start/stop).
    qint64 clockMs() const;

    qint64 elapsed() const override;

protected:
    void start() override;
    void stop() override;

private:
    bool m_realTime { false };
    double m_stepMs { 1000.0 / 120.0 };
    double m_clock { 0.0 };          // harness clock, ms
    double m_startedAt { 0.0 };      // harness clock when the driver last started
    QElapsedTimer m_wall;
};

}
