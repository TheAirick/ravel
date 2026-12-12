#pragma once

#include <QSize>

#include <cmath>
#include <optional>

namespace Ravel {

// Smart 1-in-flight viewport resize coalescer for Ladybird IPC.
// Ensures at most one resize is in flight at any moment: rapid intermediate
// geometry changes during window edge drags are coalesced to the latest size,
// which is dispatched immediately as soon as a rendered frame returns (or if
// the safety watchdog fires).
class ViewportResizeCoalescer {
public:
    struct DispatchRequest {
        QSize pixelSize;
        double dpr { 1.0 };

        bool operator==(DispatchRequest const& other) const
        {
            return pixelSize == other.pixelSize && std::abs(dpr - other.dpr) < 0.001;
        }
    };

    void reset()
    {
        m_lastDispatchedSize = {};
        m_lastDispatchedDpr = 1.0;
        m_inFlight = false;
        m_inFlightSize = {};
        m_hasPending = false;
        m_pendingSize = {};
        m_pendingDpr = 1.0;
        m_locked = false;
    }

    void setInitialViewport(QSize pixelSize, double dpr)
    {
        m_lastDispatchedSize = pixelSize;
        m_lastDispatchedDpr = clampDpr(dpr);
        m_inFlight = false;
        m_inFlightSize = {};
        m_hasPending = false;
        m_pendingSize = {};
        m_pendingDpr = m_lastDispatchedDpr;
    }

    std::optional<DispatchRequest> requestResize(QSize pixelSize, double dpr, bool forceImmediate = false)
    {
        if (pixelSize.width() < 1 || pixelSize.height() < 1)
            return std::nullopt;
        double const safeDpr = clampDpr(dpr);

        if (m_locked && !forceImmediate) {
            m_pendingSize = pixelSize;
            m_pendingDpr = safeDpr;
            m_hasPending = true;
            return std::nullopt;
        }

        if (!forceImmediate) {
            if (!m_inFlight && matches(pixelSize, safeDpr, m_lastDispatchedSize, m_lastDispatchedDpr)) {
                m_hasPending = false;
                return std::nullopt;
            }
            if (m_inFlight) {
                if (matches(pixelSize, safeDpr, m_inFlightSize, m_lastDispatchedDpr)) {
                    m_hasPending = false;
                    return std::nullopt;
                }
                m_pendingSize = pixelSize;
                m_pendingDpr = safeDpr;
                m_hasPending = true;
                return std::nullopt;
            }
        }

        return dispatchNow(pixelSize, safeDpr);
    }

    // Called when a painted frame arrives from Ladybird.
    // If `presentedPixelSize` is valid while a resize is in flight, only accepts the frame
    // when its pixel dimensions match `m_inFlightSize` within +/-2 px (DPR rounding tolerance),
    // preventing unrelated video/animation frames at the old size from flushing premature IPC.
    // The 150 ms watchdog (`onWatchdogTimeout()`) remains the safety net if a frame is dropped.
    std::optional<DispatchRequest> onFrameReady(QSize presentedPixelSize = {})
    {
        if (m_inFlight && presentedPixelSize.isValid() && !matchesWithinTolerance(presentedPixelSize, m_inFlightSize, 2))
            return std::nullopt;

        m_inFlight = false;
        m_inFlightSize = {};
        if (m_locked || !m_hasPending)
            return std::nullopt;

        QSize const nextSize = m_pendingSize;
        double const nextDpr = m_pendingDpr;
        m_hasPending = false;
        if (matches(nextSize, nextDpr, m_lastDispatchedSize, m_lastDispatchedDpr))
            return std::nullopt;
        return dispatchNow(nextSize, nextDpr);
    }

    std::optional<DispatchRequest> onWatchdogTimeout()
    {
        return onFrameReady({});
    }

    std::optional<DispatchRequest> setLocked(bool locked)
    {
        m_locked = locked;
        if (m_locked || m_inFlight || !m_hasPending)
            return std::nullopt;

        QSize const nextSize = m_pendingSize;
        double const nextDpr = m_pendingDpr;
        m_hasPending = false;
        if (matches(nextSize, nextDpr, m_lastDispatchedSize, m_lastDispatchedDpr))
            return std::nullopt;
        return dispatchNow(nextSize, nextDpr);
    }

    bool isInFlight() const { return m_inFlight; }
    QSize inFlightSize() const { return m_inFlightSize; }
    bool hasPending() const { return m_hasPending; }
    QSize pendingSize() const { return m_pendingSize; }
    QSize lastDispatchedSize() const { return m_lastDispatchedSize; }
    bool isLocked() const { return m_locked; }

private:
    static double clampDpr(double dpr) { return dpr > 0.0 ? dpr : 1.0; }

    static bool matches(QSize aSize, double aDpr, QSize bSize, double bDpr)
    {
        return aSize == bSize && std::abs(aDpr - bDpr) < 0.001;
    }

    static bool matchesWithinTolerance(QSize a, QSize b, int tolerancePx)
    {
        return std::abs(a.width() - b.width()) <= tolerancePx
            && std::abs(a.height() - b.height()) <= tolerancePx;
    }

    DispatchRequest dispatchNow(QSize pixelSize, double dpr)
    {
        m_inFlight = true;
        m_inFlightSize = pixelSize;
        m_lastDispatchedSize = pixelSize;
        m_lastDispatchedDpr = dpr;
        m_hasPending = false;
        return DispatchRequest { pixelSize, dpr };
    }

    QSize m_lastDispatchedSize;
    double m_lastDispatchedDpr { 1.0 };
    bool m_inFlight { false };
    QSize m_inFlightSize;
    bool m_hasPending { false };
    QSize m_pendingSize;
    double m_pendingDpr { 1.0 };
    bool m_locked { false };
};

}
