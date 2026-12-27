#pragma once

#include <cstddef>
#include <cstdint>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>

#include "pipeline/FrameClock.h"

// how a capture thread waits for the release of its tick (design 4.20)
enum class tick_wait_mode {
    spin,  // awake from shortly before the tick, holding its core
    sleep  // asleep on a condition variable until the release
};

/**
 * @brief one thread that releases every capture thread at the same moment of a tick
 *
 * the channels used to wait for a tick each on its own timer. the timers are late by different
 * amounts, and one thread waking more than the tolerance after the others fails the whole set.
 * here a single thread watches the clock, the way one frame sync signal triggers every camera
 * of a real rig: shortly before a tick it arms the capture threads, which then stay awake, and
 * at the tick it releases them all with one store. when this thread is late, every channel is
 * late together and the set stays synchronized.
 *
 * that is the spin mode. in sleep mode (design 4.20) nobody holds a core: the capture threads
 * sleep on a condition variable until the release and the trigger thread sleeps until the tick.
 * the wake-ups then take as long as the scheduler needs, each thread its own time.
 *
 * a capture thread that is not ready at the tick, because its picture took long to decode or
 * because it woke late, is waited for up to maxReleaseDelay: the release comes late for all
 * rather than on time for some. only when the limit runs out is the tick released without it,
 * and that channel is missing from the set.
 *
 * start() and stop() belong to one controlling thread. waitForTick() is called by the capture
 * threads, requestStop() by anyone
 */
class TickTrigger {
public:
    /**
     * @param expectedWaiters number of capture threads a release waits for
     * @param maxReleaseDelay longest time a release is held back after its tick. zero never waits
     */
    TickTrigger(const FrameClock& clock, size_t expectedWaiters, std::chrono::nanoseconds maxReleaseDelay,
                tick_wait_mode waitMode = tick_wait_mode::spin);
    ~TickTrigger();

    TickTrigger(const TickTrigger&) = delete;
    TickTrigger& operator=(const TickTrigger&) = delete;

    void start();

    /**
     * @brief wakes every waiting thread and ends the trigger thread. does not block
     */
    void requestStop();

    /**
     * @brief requestStop(), then waits for the trigger thread to end
     */
    void stop();

    /**
     * @brief blocks until a tick that is not below minTick is released
     *
     * a caller that arrives after a tick was armed and released waits for the next one:
     * it never returns a tick that is already over
     * @return the tick, or nothing when the trigger was stopped
     */
    std::optional<uint64_t> waitForTick(uint64_t minTick);

    uint64_t get_delayed_total() const;
    uint64_t get_unwaited_total() const;

private:
    void run();
    // one tick each: arm, wait for the tick and for late threads, release. false when stopped
    bool releaseSpinning(uint64_t tick, capture_clock_t::time_point tickTime);
    bool releaseAsleep(uint64_t tick, capture_clock_t::time_point tickTime);

    FrameClock _clock;
    size_t _expectedWaiters;
    std::chrono::nanoseconds _maxReleaseDelay;
    tick_wait_mode _waitMode;
    std::thread _thread;

    std::mutex _mutex;
    std::condition_variable _armed;     // a tick was armed, or the trigger was stopped
    std::condition_variable _stopped;   // the trigger thread waits here: for the arm time, and in sleep mode for the
                                        // tick and for late threads
    std::condition_variable _released;  // sleep mode: a tick was released, or the trigger was stopped
    bool _hasArmedTick;                 // guarded by _mutex
    uint64_t _armedTick;                // guarded by _mutex
    // number of ticks released so far, that is the latest released tick + 1. read while spinning
    std::atomic<uint64_t> _releasedCount;
    std::atomic<size_t> _readyCount;       // capture threads awake and waiting for the armed tick
    std::atomic<uint64_t> _delayedTotal;   // ticks released late because a thread was waited for
    std::atomic<uint64_t> _unwaitedTotal;  // ticks released without every thread: the limit ran out
    std::atomic<bool> _stopRequested;
};
