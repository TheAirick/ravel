#include "motion/FixedStepAnimationDriver.h"

#include <cmath>

namespace Ravel {

FixedStepAnimationDriver::FixedStepAnimationDriver(QObject* parent)
    : QAnimationDriver(parent)
{
}

qint64 FixedStepAnimationDriver::clockMs() const
{
    return static_cast<qint64>(std::llround(m_clock));
}

qint64 FixedStepAnimationDriver::elapsed() const
{
    // QUnifiedTimer adds this to the time the driver started, so report time since start().
    return static_cast<qint64>(std::llround(m_clock - m_startedAt));
}

void FixedStepAnimationDriver::start()
{
    m_startedAt = m_clock;
    QAnimationDriver::start();
}

void FixedStepAnimationDriver::stop()
{
    QAnimationDriver::stop();
}

void FixedStepAnimationDriver::step()
{
    m_clock += m_stepMs;
    if (isRunning())
        advance();
}

}
