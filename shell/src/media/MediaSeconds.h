#pragma once

#include <algorithm>
#include <cmath>

namespace Ravel {

inline double boundedMediaSeconds(double value)
{
    return std::isfinite(value) ? std::clamp(value, 0.0, 365.0 * 24 * 60 * 60) : 0.0;
}

}
