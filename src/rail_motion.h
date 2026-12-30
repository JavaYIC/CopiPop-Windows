#pragma once

#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>

namespace clipnest {

// Normalized travel keeps the rail in the same place across DPI and window size changes.
class RailMotion {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    double position() const { return position_; }
    bool running() const { return position_ != target_; }

    void start(bool open, bool animate, Time now = Clock::now()) {
        advance(now);
        from_ = position_;
        target_ = open ? 1.0 : 0.0;
        if (!animate || from_ == target_) {
            position_ = target_;
            return;
        }
        start_ = now;
        // A reversal travels only the remaining distance, starting at the current frame.
        durationMs_ = (open ? 235.0 : 185.0) * std::sqrt(std::abs(target_ - from_));
    }

    void advance(Time now = Clock::now()) {
        if (!running()) return;
        const double elapsed = std::chrono::duration<double, std::milli>(now - start_).count();
        if (elapsed >= durationMs_) {
            position_ = target_;
            return;
        }
        const double t = (std::max)(0.0, elapsed / durationMs_);
        // Zero velocity at both ends. Peak speed is one third of the way through.
        const double eased = t * t * (6.0 - 8.0 * t + 3.0 * t * t);
        position_ = std::clamp(from_ + (target_ - from_) * eased, 0.0, 1.0);
    }

private:
    Time start_{};
    double from_ = 0, target_ = 0, position_ = 0, durationMs_ = 0;
};

// Wait on the UI thread for the next frame OR input. No worker, busy loop or
// change to the system timer resolution. A normal timed wait works on older systems.
class RailFrameClock {
public:
    void start(HWND window) {
        const auto dc = GetDC(window);
        const int hz = dc ? GetDeviceCaps(dc, VREFRESH) : 0;
        if (dc) ReleaseDC(window, dc);
        period_ = std::chrono::microseconds(1'000'000 / std::clamp(hz, 60, 240));
        timer_.reset(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                            TIMER_MODIFY_STATE | SYNCHRONIZE));
        next_ = RailMotion::Clock::now() + period_;
        armed_ = false;
    }

    void stop() { timer_.reset(); armed_ = false; }

    bool wait() {
        const auto remaining = next_ - RailMotion::Clock::now();
        if (remaining > RailMotion::Clock::duration::zero()) {
            HANDLE timer = timer_.get();
            if (timer && !armed_) {
                LARGE_INTEGER due{};
                const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count();
                due.QuadPart = -(std::max)(1LL, ns / 100);
                armed_ = SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) != FALSE;
            }
            const DWORD count = armed_ ? 1 : 0;
            const DWORD timeout = armed_ ? 50U :
                static_cast<DWORD>(std::chrono::ceil<std::chrono::milliseconds>(remaining).count());
            if (MsgWaitForMultipleObjectsEx(count, &timer, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE)
                == WAIT_OBJECT_0 + count) return false;
        }
        // Drop missed frames instead of replaying them after a slow paint.
        armed_ = false;
        next_ += period_;
        const auto now = RailMotion::Clock::now();
        if (next_ <= now) next_ = now + period_;
        return true;
    }

private:
    std::unique_ptr<void, decltype(&CloseHandle)> timer_{nullptr, &CloseHandle};
    std::chrono::microseconds period_{};
    RailMotion::Time next_{};
    bool armed_ = false;
};

} // namespace clipnest
