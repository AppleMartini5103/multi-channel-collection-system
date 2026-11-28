#include <cstdint>

#include <chrono>

#include <catch2/catch_test_macros.hpp>

#include "model/CaptureLimits.h"
#include "pipeline/FrameClock.h"

namespace {

using std::chrono::milliseconds;
using std::chrono::nanoseconds;

capture_clock_t::time_point epoch() {
    return capture_clock_t::time_point(std::chrono::seconds(500));
}

}  // namespace

TEST_CASE("FrameClock places tick n at epoch + n / fps") {
    const FrameClock clock(epoch(), 20);
    REQUIRE(clock.get_tick_time(0) == epoch());
    REQUIRE(clock.get_tick_time(1) == epoch() + milliseconds(50));
    REQUIRE(clock.get_tick_time(20) == epoch() + std::chrono::seconds(1));
}

TEST_CASE("FrameClock does not accumulate rounding error at 30 fps") {
    const FrameClock clock(epoch(), 30);
    // 1 / 30 s is not a whole number of nanoseconds. after one hour the tick must still be exact
    constexpr uint64_t TICKS_PER_HOUR = 30ULL * 3600ULL;
    REQUIRE(clock.get_tick_time(TICKS_PER_HOUR) == epoch() + std::chrono::hours(1));
}

TEST_CASE("FrameClock returns tick 0 before and at the epoch") {
    const FrameClock clock(epoch(), 30);
    REQUIRE(clock.get_next_tick(epoch() - milliseconds(5)) == 0);
    REQUIRE(clock.get_next_tick(epoch()) == 0);
}

TEST_CASE("FrameClock returns the first tick that is not in the past") {
    const FrameClock clock(epoch(), 20);
    REQUIRE(clock.get_next_tick(epoch() + nanoseconds(1)) == 1);
    REQUIRE(clock.get_next_tick(epoch() + milliseconds(50)) == 1);
    REQUIRE(clock.get_next_tick(epoch() + milliseconds(50) + nanoseconds(1)) == 2);
    REQUIRE(clock.get_next_tick(epoch() + milliseconds(120)) == 3);
}

TEST_CASE("FrameClock covers the whole allowed rate range") {
    for (int fps = MIN_CAPTURE_FPS; fps <= MAX_CAPTURE_FPS; ++fps) {
        const FrameClock clock(epoch(), fps);
        const auto oneSecondTick = static_cast<uint64_t>(fps);
        REQUIRE(clock.get_tick_time(oneSecondTick) == epoch() + std::chrono::seconds(1));
        REQUIRE(clock.get_next_tick(epoch() + std::chrono::seconds(1)) == oneSecondTick);
    }
}

TEST_CASE("CaptureLimits accepts only the range the assignment allows") {
    REQUIRE_FALSE(isValidCaptureFps(MIN_CAPTURE_FPS - 1));
    REQUIRE(isValidCaptureFps(MIN_CAPTURE_FPS));
    REQUIRE(isValidCaptureFps(MAX_CAPTURE_FPS));
    REQUIRE_FALSE(isValidCaptureFps(MAX_CAPTURE_FPS + 1));

    REQUIRE_FALSE(isValidChannelCount(MIN_CHANNEL_COUNT - 1));
    REQUIRE(isValidChannelCount(MIN_CHANNEL_COUNT));
    REQUIRE(isValidChannelCount(MAX_CHANNEL_COUNT));
    REQUIRE_FALSE(isValidChannelCount(MAX_CHANNEL_COUNT + 1));
}
