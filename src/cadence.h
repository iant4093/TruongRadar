#pragma once
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <limits>

namespace radar {
namespace cadence_detail {
// First frame strictly after elapsed, measured in QPC ticks since start.
// Only multiply the fractional second, even after a long stall or sleep.
constexpr std::int64_t nextFrame(std::int64_t elapsed, std::int64_t frequency, int hz) noexcept {
    const auto phase = elapsed % frequency;
    const auto frame = phase * hz / frequency + 1;
    return elapsed - phase + (frame * frequency + hz - 1) / hz;
}
}

// Single owner on the message-loop thread. A null handle tells the caller
// to use its ordinary window timer, including if the OS rejects a rearm.
class Cadence {
    HANDLE timer_{};
    std::int64_t frequency_{}, origin_{}, deadline_{};
    int hz_{};

public:
    Cadence() = default;
    Cadence(const Cadence&) = delete;
    Cadence& operator=(const Cadence&) = delete;
    ~Cadence() { stop(); }

    HANDLE handle() const noexcept { return timer_; }

    void stop() noexcept {
        if (!timer_) return;
        CancelWaitableTimer(timer_);
        CloseHandle(timer_);
        timer_ = nullptr;
    }

    bool start(int hz) noexcept {
        if (timer_ && hz == hz_) return true;
        stop();
        LARGE_INTEGER frequency{}, now{};
        if (hz <= 0 || !QueryPerformanceFrequency(&frequency) || frequency.QuadPart < hz ||
            frequency.QuadPart > (std::numeric_limits<std::int64_t>::max)() / (hz + 1LL) ||
            !QueryPerformanceCounter(&now)) return false;
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_MODIFY_STATE | SYNCHRONIZE);
        if (!timer_) return false;
        hz_ = hz;
        frequency_ = frequency.QuadPart;
        origin_ = deadline_ = now.QuadPart;
        advance();
        return timer_ != nullptr;
    }

    // Call once after consuming the auto-reset signal. Skip missed frames
    // instead of replaying them, and never repeat an early wake's deadline.
    void advance() noexcept {
        if (!timer_) return;
        LARGE_INTEGER now{};
        if (!QueryPerformanceCounter(&now)) { stop(); return; }
        const auto base = (std::max)(now.QuadPart, deadline_);
        deadline_ = origin_ + cadence_detail::nextFrame(base - origin_, frequency_, hz_);
        // Negative means relative. The schedule stays anchored to QPC and
        // is independent of changes to the system's date or time.
        LARGE_INTEGER due{};
        due.QuadPart = -((deadline_ - now.QuadPart) * 10'000'000 + frequency_ - 1) / frequency_;
        if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) stop();
    }
};
}
