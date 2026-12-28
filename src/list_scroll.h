#pragma once

#include <windows.h>
#include <algorithm>
#include <cstdint>

namespace clipnest {
// Keep fractional input, including trackpad sub-steps. A single WM_MOUSEWHEEL
// can contain several notches. Clamp only at the actual document boundaries.
inline int wheelPosition(int shown, int limit, int step, int delta, int& remainder) {
    if ((delta > 0 && remainder < 0) || (delta < 0 && remainder > 0)) remainder = 0;
    const int64_t units = static_cast<int64_t>(delta) * step + remainder;
    const auto position = static_cast<int>(std::clamp<int64_t>(
        (std::min)(shown, limit) + units / WHEEL_DELTA, 0, limit));
    const bool edge = (position == 0 && units < 0) || (position == limit && units > 0);
    remainder = edge ? 0 : static_cast<int>(units % WHEEL_DELTA);
    return position;
}
} // namespace clipnest
