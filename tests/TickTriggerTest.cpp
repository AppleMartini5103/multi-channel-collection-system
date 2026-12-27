#include <cstddef>
#include <cstdint>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "model/CaptureLimits.h"
#include "pipeline/TickTrigger.h"

namespace {

constexpr int TEST_FPS = 30;
constexpr size_t TEST_THREADS = 4;
constexpr uint64_t TEST_TICKS = 30;
constexpr std::chrono::milliseconds START_LEAD(50);
// the late thread of the delay test: how far behind every tick it arrives, and for how many ticks
constexpr std::chrono::milliseconds LATE_BY(5);
constexpr uint64_t LATE_ROUNDS = 10;

struct stamp {
    uint64_t tick = 0;
    capture_clock_t::time_point time;
};

// processor time the calling thread has used so far
std::chrono::nanoseconds readThreadCpuTime() {
#ifdef _WIN32
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user) == 0) {
        return std::chrono::nanoseconds(0);
    }
    const auto toTicks = [](const FILETIME& time) {
        return (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    };
    // a FILETIME counts steps of 100 ns
    return std::chrono::nanoseconds((toTicks(kernel) + toTicks(user)) * 100);
#else
    timespec time{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) != 0) {
        return std::chrono::nanoseconds(0);
    }
    return std::chrono::seconds(time.tv_sec) + std::chrono::nanoseconds(time.tv_nsec);
#endif
}

// processor time one thread uses while it waits for this many ticks
std::chrono::nanoseconds measureWaitingCpuTime(tick_wait_mode mode, uint64_t ticks) {
    const FrameClock clock(capture_clock_t::now() + START_LEAD, TEST_FPS);
    TickTrigger trigger(clock, 1, std::chrono::nanoseconds(0), mode);
    trigger.start();
    std::chrono::nanoseconds used{0};
    std::thread waiter([&trigger, &used, ticks]() {
        const std::chrono::nanoseconds before = readThreadCpuTime();
        uint64_t next = 0;
        for (uint64_t count = 0; count < ticks; ++count) {
            const std::optional<uint64_t> tick = trigger.waitForTick(next);
            if (!tick.has_value()) {
                return;
            }
            next = *tick + 1;
        }
        used = readThreadCpuTime() - before;
    });
    waiter.join();
    trigger.stop();
    return used;
}

const char* toText(tick_wait_mode mode) {
    return mode == tick_wait_mode::sleep ? "sleep" : "spin";
}

}  // namespace

TEST_CASE("TickTrigger releases every waiting thread for the same tick, once per tick") {
    const tick_wait_mode mode = GENERATE(tick_wait_mode::spin, tick_wait_mode::sleep);
    CAPTURE(toText(mode));
    const FrameClock clock(capture_clock_t::now() + START_LEAD, TEST_FPS);
    TickTrigger trigger(clock, TEST_THREADS, clock.get_period() / 4, mode);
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
    const tick_wait_mode mode = GENERATE(tick_wait_mode::spin, tick_wait_mode::sleep);
    CAPTURE(toText(mode));
    const FrameClock clock(capture_clock_t::now() + START_LEAD, TEST_FPS);
    TickTrigger trigger(clock, 1, std::chrono::nanoseconds(0), mode);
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
    const tick_wait_mode mode = GENERATE(tick_wait_mode::spin, tick_wait_mode::sleep);
    CAPTURE(toText(mode));
    // the first tick is a minute away: the waiter can only return through the stop
    const FrameClock clock(capture_clock_t::now() + std::chrono::seconds(60), TEST_FPS);
    TickTrigger trigger(clock, 1, std::chrono::nanoseconds(0), mode);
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
    const tick_wait_mode mode = GENERATE(tick_wait_mode::spin, tick_wait_mode::sleep);
    CAPTURE(toText(mode));
    // the first tick is a minute away
    const FrameClock clock(capture_clock_t::now() + std::chrono::seconds(60), TEST_FPS);
    TickTrigger trigger(clock, 1, std::chrono::nanoseconds(0), mode);
    REQUIRE(trigger.get_delayed_total() == 0);
    REQUIRE(trigger.get_unwaited_total() == 0);
    trigger.start();
    trigger.stop();
    REQUIRE(trigger.get_delayed_total() == 0);
    REQUIRE(trigger.get_unwaited_total() == 0);
}

TEST_CASE("TickTrigger counts the ticks it released without every thread, and none as delayed when it never waits") {
    const tick_wait_mode mode = GENERATE(tick_wait_mode::spin, tick_wait_mode::sleep);
    CAPTURE(toText(mode));
    // two threads are expected and one comes: with no wait limit every tick goes out without the other
    const FrameClock clock(capture_clock_t::now() + START_LEAD, TEST_FPS);
    TickTrigger trigger(clock, 2, std::chrono::nanoseconds(0), mode);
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

TEST_CASE("TickTrigger holds a tick back for a thread that is late, and counts it as delayed") {
    const tick_wait_mode mode = GENERATE(tick_wait_mode::spin, tick_wait_mode::sleep);
    CAPTURE(toText(mode));
    // two threads are expected. the second one arrives a few milliseconds after every tick,
    // well inside the wait limit of half a period
    const FrameClock clock(capture_clock_t::now() + START_LEAD, TEST_FPS);
    TickTrigger trigger(clock, 2, clock.get_period() / 2, mode);
    trigger.start();

    std::vector<uint64_t> early;
    std::vector<uint64_t> late;
    std::thread earlyThread([&trigger, &early]() {
        uint64_t next = 0;
        for (uint64_t round = 0; round < LATE_ROUNDS; ++round) {
            const std::optional<uint64_t> tick = trigger.waitForTick(next);
            if (!tick.has_value()) {
                return;
            }
            early.push_back(*tick);
            next = *tick + 1;
        }
    });
    std::thread lateThread([&trigger, &late, &clock]() {
        uint64_t next = 0;
        for (uint64_t round = 0; round < LATE_ROUNDS; ++round) {
            // busy past the next tick: the trigger finds this thread missing at the tick
            std::this_thread::sleep_until(clock.get_tick_time(clock.get_next_tick(capture_clock_t::now())) + LATE_BY);
            const std::optional<uint64_t> tick = trigger.waitForTick(next);
            if (!tick.has_value()) {
                return;
            }
            late.push_back(*tick);
            next = *tick + 1;
        }
    });
    lateThread.join();
    trigger.requestStop();
    earlyThread.join();
    trigger.stop();

    REQUIRE(late.size() == LATE_ROUNDS);
    // the late thread was waited for: ticks went out late with both threads, and it got them
    REQUIRE(trigger.get_delayed_total() >= LATE_ROUNDS / 2);
    size_t shared = 0;
    for (const uint64_t tick : late) {
        if (std::find(early.begin(), early.end(), tick) != early.end()) {
            shared += 1;
        }
    }
    REQUIRE(shared >= LATE_ROUNDS / 2);
}

TEST_CASE("TickTrigger lets a thread sleep through its wait in sleep mode and holds the core in spin mode") {
    // in spin mode the thread is awake from the arming to the release of every tick. asleep it
    // only wakes to take the tick. the thread times of Windows come in steps of 15.6 ms: the
    // ceiling is two of them
    constexpr uint64_t TICKS = 90;
    constexpr std::chrono::milliseconds SLEEP_CEILING(32);
    const std::chrono::nanoseconds sleeping = measureWaitingCpuTime(tick_wait_mode::sleep, TICKS);
    const std::chrono::nanoseconds spinning = measureWaitingCpuTime(tick_wait_mode::spin, TICKS);
    INFO("sleep_us=" << std::chrono::duration_cast<std::chrono::microseconds>(sleeping).count()
                     << " spin_us=" << std::chrono::duration_cast<std::chrono::microseconds>(spinning).count());
    REQUIRE(sleeping < SLEEP_CEILING);
    REQUIRE(spinning >= sleeping * 2);
}
