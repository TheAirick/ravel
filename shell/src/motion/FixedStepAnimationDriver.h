#pragma once

#include <QAnimationDriver>

namespace Ravel {

// RAV-53 §5.2: an animation clock the motion harness moves by hand.
//
// Every step() moves the clock exactly `stepMs` (1000 / 120 ms by default), so every run
// (--record-motion, curve checks, and --verify-motion budgets) produces identical 120 Hz frames.
//
// Animations only advance when the harness calls step(); install() it after the window exists
// and uninstall() it when done.
class FixedStepAnimationDriver : public QAnimationDriver {
    Q_OBJECT

public:
    explicit FixedStepAnimationDriver(QObject* parent = nullptr);

    void setStepMs(double stepMs) { m_stepMs = stepMs; }
    double stepMs() const { return m_stepMs; }

    // Moves the clock one fixed step and ticks every running animation.
    void step();

    // The harness's own clock in ms (monotonic across driver start/stop).
    qint64 clockMs() const;

    qint64 elapsed() const override;

protected:
    void start() override;
    void stop() override;

private:
    double m_stepMs { 1000.0 / 120.0 };
    double m_clock { 0.0 };          // harness clock, ms
    double m_startedAt { 0.0 };      // harness clock when the driver last started
};

}
