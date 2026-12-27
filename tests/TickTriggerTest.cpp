#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "model/CaptureLimits.h"
#include "pipeline/TickTrigger.h"

namespace {

constexpr int TEST_FPS = 30;
constexpr size_t TEST_THREADS = 4;
constexpr uint64_t TEST_TICKS = 30;
constexpr std::chrono::milliseconds START_LEAD(50);

struct stamp {
    uint64_t tick = 0;
    capture_clock_t::time_point time;
};

}  // namespace

TEST_CASE("TickTrigger releases every waiting thread for the same tick, once per tick") {
    const FrameClock clock(capture_clock_t::now() + START_LEAD, TEST_FPS);
    TickTrigger trigger(clock, TEST_THREADS, clock.get_period() / 4);
    trigger.start();

    std::vector<std::vector<stamp>> stamps(TEST_THREADS);
    std::vector<std::thread> threads;
    for (size_t index = 0; index < TEST_THREADS; ++index) {
        threads.emplace_back([&trigger, &stamps, index]() {
            uint64_t nextAllowed = 0;
            for (uint64_t count = 0; count < TEST_TICKS; ++count) {
                const std::optional<uint64_t> tick = trigger.waitForTick(nextAllowed);
                if (!tick.has_value()) {
                    return;
                }
                stamps[index].push_back(stamp{*tick, capture_clock_t::now()});
                nextAllowed = *tick + 1;
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    trigger.stop();

    for (size_t index = 0; index < TEST_THREADS; ++index) {
        REQUIRE(stamps[index].size() == TEST_TICKS);
        for (size_t item = 1; item < stamps[index].size(); ++item) {
            // a tick is handed out once and never goes back
            REQUIRE(stamps[index][item].tick > stamps[index][item - 1].tick);
        }
        for (const stamp& taken : stamps[index]) {
            // never before the tick: the release comes at the tick or after it
            REQUIRE(taken.time >= clock.get_tick_time(taken.tick));
        }
    }

    // ticks every thread saw: on those the stamps must lie within the tolerance of the assignment.
    // a loaded test machine may make a thread miss a tick, so the share is checked, not every tick
    size_t common = 0;
    size_t synchronized = 0;
    for (const stamp& first : stamps[0]) {
        capture_clock_t::time_point earliest = first.time;
        capture_clock_t::time_point latest = first.time;
        bool everywhere = true;
        for (size_t index = 1; index < TEST_THREADS; ++index) {
            const auto found = std::find_if(stamps[index].begin(), stamps[index].end(), [&first](const stamp& other) {
                return other.tick == first.tick;
            });
            if (found == stamps[index].end()) {
                everywhere = false;
                break;
            }
            earliest = std::min(earliest, found->time);
            latest = std::max(latest, found->time);
        }
        if (everywhere) {
            common += 1;
            if (latest - earliest <= SYNC_TOLERANCE) {
                synchronized += 1;
            }
        }
    }
    INFO("common=" << common << " synchronized=" << synchronized);
    REQUIRE(common >= TEST_TICKS / 2);
    REQUIRE(synchronized * 10 >= common * 9);
}

TEST_CASE("TickTrigger gives a thread that comes late the next tick, not one that is over") {
    const FrameClock clock(capture_clock_t::now() + START_LEAD, TEST_FPS);
    TickTrigger trigger(clock, 1, std::chrono::nanoseconds(0));
    trigger.start();

    const std::optional<uint64_t> first = trigger.waitForTick(0);
    REQUIRE(first.has_value());
    // three periods pass before the thread asks again
    std::this_thread::sleep_for(clock.get_period() * 3);
    const std::optional<uint64_t> second = trigger.waitForTick(*first + 1);
    REQUIRE(second.has_value());
    REQUIRE(*second >= *first + 3);
    REQUIRE(capture_clock_t::now() >= clock.get_tick_time(*second));
    // and it was not held back longer than about one period
    REQUIRE(capture_clock_t::now() - clock.get_tick_time(*second) < clock.get_period());

    // a tick far ahead is waited for, not answered with the current one
    const std::optional<uint64_t> ahead = trigger.waitForTick(*second + 5);
    REQUIRE(ahead.has_value());
    REQUIRE(*ahead >= *second + 5);
    trigger.stop();
}

TEST_CASE("TickTrigger wakes a waiting thread when it is stopped") {
    // the first tick is a minute away: the waiter can only return through the stop
    const FrameClock clock(capture_clock_t::now() + std::chrono::seconds(60), TEST_FPS);
    TickTrigger trigger(clock, 1, std::chrono::nanoseconds(0));
    trigger.start();

    std::optional<uint64_t> result = 1;
    std::thread waiter([&trigger, &result]() {
        result = trigger.waitForTick(0);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const capture_clock_t::time_point before = capture_clock_t::now();
    trigger.requestStop();
    waiter.join();
    REQUIRE_FALSE(result.has_value());
    REQUIRE(capture_clock_t::now() - before < std::chrono::seconds(5));

    // a call after the stop returns at once
    REQUIRE_FALSE(trigger.waitForTick(0).has_value());
    trigger.stop();
    trigger.stop();
}

TEST_CASE("TickTrigger counts nothing as late before it has released a tick") {
    // the first tick is a minute away
    const FrameClock clock(capture_clock_t::now() + std::chrono::seconds(60), TEST_FPS);
    TickTrigger trigger(clock, 1, std::chrono::nanoseconds(0));
    REQUIRE(trigger.get_delayed_total() == 0);
    REQUIRE(trigger.get_unwaited_total() == 0);
    trigger.start();
    trigger.stop();
    REQUIRE(trigger.get_delayed_total() == 0);
    REQUIRE(trigger.get_unwaited_total() == 0);
}

TEST_CASE("TickTrigger counts the ticks it released without every thread, and none as delayed when it never waits") {
    // two threads are expected and one comes: with no wait limit every tick goes out without the other
    const FrameClock clock(capture_clock_t::now() + START_LEAD, TEST_FPS);
    TickTrigger trigger(clock, 2, std::chrono::nanoseconds(0));
    trigger.start();

    uint64_t next = 0;
    for (int round = 0; round < 3; ++round) {
        const std::optional<uint64_t> tick = trigger.waitForTick(next);
        REQUIRE(tick.has_value());
        next = *tick + 1;
    }
    trigger.stop();

    REQUIRE(trigger.get_unwaited_total() >= 3);
    REQUIRE(trigger.get_delayed_total() == 0);
}
