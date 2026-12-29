#include "cadence.h"
#include <cassert>
#include <cstdio>

using radar::cadence_detail::nextFrame;

int main() {
    constexpr std::int64_t frequency = 10'000'000;
    for (int hz : {30, 60}) {
        std::int64_t at = 0;
        for (int i = 1; i <= hz * 60; ++i) {
            at = nextFrame(at, frequency, hz);
            assert(at == (i * frequency + hz - 1) / hz);
        }
        assert(at == 60 * frequency);
        // A long pause must not trigger a burst of catch-up frames.
        constexpr auto asleep = 90LL * 24 * 3600 * frequency;
        assert(nextFrame(asleep + frequency - 1, frequency, hz) == asleep + frequency);
        const auto late = asleep + 9'123'456;
        const auto next = nextFrame(late, frequency, hz);
        assert(next > late && next - late <= (frequency + hz - 1) / hz);
    }

    radar::Cadence clock;
    assert(!clock.handle() && !clock.start(0) && !clock.start(-1));
    clock.advance();
    DWORD before = 0, after = 0;
    assert(GetProcessHandleCount(GetCurrentProcess(), &before));
    for (int hz : {60, 30, 60}) {
        assert(clock.start(hz));
        const auto timer = clock.handle();
        assert(timer && WaitForSingleObject(timer, 2000) == WAIT_OBJECT_0);
        assert(WaitForSingleObject(timer, 0) == WAIT_TIMEOUT);
        clock.advance();
        assert(clock.start(hz) && clock.handle() == timer);
        assert(WaitForSingleObject(timer, 2000) == WAIT_OBJECT_0);
    }
    assert(!clock.start(0) && !clock.handle());
    assert(clock.start(60));
    clock.stop();
    clock.stop();
    assert(!clock.handle());
    assert(GetProcessHandleCount(GetCurrentProcess(), &after) && after == before);
    std::puts("PASS  30 and 60 Hz pacing, skipped deadlines, rearming and cleanup");
}
