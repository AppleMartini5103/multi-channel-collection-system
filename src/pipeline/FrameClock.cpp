#include "pipeline/FrameClock.h"

namespace {

constexpr int64_t NANOSECONDS_PER_SECOND = 1000000000;

}  // namespace

FrameClock::FrameClock(capture_clock_t::time_point epoch, int fps)
    : _epoch(epoch)
    , _fps(fps < 1 ? 1 : fps) {
}

capture_clock_t::time_point FrameClock::get_tick_time(uint64_t tick) const {
    const int64_t offsetNs = static_cast<int64_t>(tick) * NANOSECONDS_PER_SECOND / _fps;
    return _epoch + std::chrono::duration_cast<capture_clock_t::duration>(std::chrono::nanoseconds(offsetNs));
}

uint64_t FrameClock::get_next_tick(capture_clock_t::time_point now) const {
    if (now <= _epoch) {
        return 0;
    }
    const int64_t elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(now - _epoch).count();
    // ceil(elapsed * fps / 1e9) without floating point
    const int64_t scaled = elapsedNs * _fps;
    const int64_t tick = (scaled + NANOSECONDS_PER_SECOND - 1) / NANOSECONDS_PER_SECOND;
    return static_cast<uint64_t>(tick);
}

std::chrono::nanoseconds FrameClock::get_period() const {
    return std::chrono::nanoseconds(NANOSECONDS_PER_SECOND / _fps);
}

int FrameClock::get_fps() const {
    return _fps;
}
