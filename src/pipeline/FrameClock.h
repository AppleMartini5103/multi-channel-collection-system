#pragma once

#include <chrono>
#include <cstdint>

#include "model/VideoFrame.h"

/**
 * @brief the one time base every channel captures on
 *
 * tick n happens at epoch + n / fps. the time of a tick is computed from the tick index,
 * never accumulated, so the rounding error does not grow with running time.
 * pure value type: it never reads a clock. the caller passes the current time in
 */
class FrameClock {
public:
    /**
     * @param epoch time of tick 0
     * @param fps common capture rate. the caller validates it with isValidCaptureFps()
     */
    FrameClock(capture_clock_t::time_point epoch, int fps);

    capture_clock_t::time_point get_tick_time(uint64_t tick) const;

    /**
     * @brief first tick whose time is not before now
     */
    uint64_t get_next_tick(capture_clock_t::time_point now) const;

    std::chrono::nanoseconds get_period() const;

    int get_fps() const;

private:
    capture_clock_t::time_point _epoch;
    int _fps;
};
