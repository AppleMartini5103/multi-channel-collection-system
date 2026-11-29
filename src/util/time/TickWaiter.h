#pragma once

#include <chrono>

/**
 * @brief asks the operating system for a 1 ms timer while it lives
 *
 * Windows wakes sleeping threads on a coarse timer by default (up to 15.6 ms late), which is
 * far outside the 2 ms the channels have to stay within. on other systems this does nothing
 */
class TimerResolutionGuard {
public:
    TimerResolutionGuard();
    ~TimerResolutionGuard();

    TimerResolutionGuard(const TimerResolutionGuard&) = delete;
    TimerResolutionGuard& operator=(const TimerResolutionGuard&) = delete;

private:
    bool _raised;
};

/**
 * @brief lets the calling thread run ahead of normal threads when it becomes ready
 *
 * a capture thread does almost nothing but wait for its tick, while the encoder threads keep
 * every core busy. without this the wake-up at the tick can be held back by a whole time slice.
 * on Windows the thread priority is raised; on other systems this does nothing
 * @return false when the priority could not be changed
 */
bool raiseCurrentThreadPriority();

/**
 * @brief blocks the calling thread until the steady clock reaches target
 *
 * sleeps for most of the wait and yields through the last stretch, so that the wake-up
 * does not depend on the granularity of the sleep. call from a capture thread only
 */
void waitUntilTick(std::chrono::steady_clock::time_point target);

/**
 * @brief one turn of a loop that waits without giving the processor away
 *
 * yield() hands the core to whatever
 * thread is ready on it, and that thread may keep it for
 * milliseconds. a thread that has to act within microseconds
 * of an event stays on its core and
 * only tells the processor that it is spinning. use for stretches of a few
 * milliseconds at most
 */
void relaxProcessor();
