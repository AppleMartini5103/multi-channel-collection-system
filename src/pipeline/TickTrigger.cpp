#include "pipeline/TickTrigger.h"

#include <algorithm>

#include "util/log/Logger.h"
#include "util/time/TickWaiter.h"

namespace {

// how long before a tick the capture threads are woken. they spend this stretch spinning on
// their core without yielding it, so that at the tick nothing but one load stands between the
// release and the stamp. the same stretch
// the single timer wait used before
constexpr std::chrono::microseconds ARM_LEAD(2000);

}  // namespace

TickTrigger::TickTrigger(const FrameClock& clock, size_t expectedWaiters, std::chrono::nanoseconds maxReleaseDelay,
                         tick_wait_mode waitMode)
    : _clock(clock)
    , _plan(nullptr)
    , _expectedWaiters(expectedWaiters)
    , _maxReleaseDelay(maxReleaseDelay)
    , _waitMode(waitMode)
    , _hasArmedTick(false)
    , _armedTick(0)
    , _armedExpected(expectedWaiters)
    , _releasedCount(0)
    , _readyCount(0)
    , _delayedTotal(0)
    , _unwaitedTotal(0)
    , _stopRequested(false) {
}

TickTrigger::TickTrigger(const FrameClock& clock, ChannelPlan& plan, std::chrono::nanoseconds maxReleaseDelay,
                         tick_wait_mode waitMode)
    : TickTrigger(clock, plan.get_count_at(0), maxReleaseDelay, waitMode) {
    _plan = &plan;
}

TickTrigger::~TickTrigger() {
    stop();
}

void TickTrigger::start() {
    if (_thread.joinable()) {
        return;
    }
    _thread = std::thread([this]() {
        run();
    });
}

void TickTrigger::requestStop() {
    _stopRequested.store(true);
    {
        // taken so that a thread between its check and its wait cannot miss the wake-up
        const std::lock_guard<std::mutex> lock(_mutex);
    }
    _armed.notify_all();
    _stopped.notify_all();
    _released.notify_all();
}

void TickTrigger::stop() {
    requestStop();
    if (_thread.joinable()) {
        _thread.join();
    }
}

std::optional<uint64_t> TickTrigger::scheduleChannelCount(size_t count) {
    // lock order: this mutex, then the one of the plan. the plan calls nothing back
    const std::lock_guard<std::mutex> lock(_mutex);
    if (_plan == nullptr || _stopRequested.load()) {
        return std::nullopt;
    }
    // the armed tick was armed with its count and may be in the hands of the capture threads.
    // every later tick is armed under this lock, after this change
    return _plan->changeFrom(count, _hasArmedTick ? _armedTick + 1 : 0);
}

size_t TickTrigger::get_expected_waiters(uint64_t tick) const {
    return _plan != nullptr ? _plan->get_count_at(tick) : _expectedWaiters;
}

std::optional<uint64_t> TickTrigger::waitForTick(uint64_t minTick, size_t waiter) {
    uint64_t tick = 0;
    {
        std::unique_lock<std::mutex> lock(_mutex);
        _armed.wait(lock, [this, minTick]() {
            return _stopRequested.load() ||
                   (_hasArmedTick && _armedTick >= minTick && _releasedCount.load() <= _armedTick);
        });
        if (_stopRequested.load()) {
            return std::nullopt;
        }
        if (_plan != nullptr && waiter >= _armedExpected) {
            // design 4.22: the armed tick no longer has this channel. not counted: the release
            // waits for the threads of the channels that stay
            return std::nullopt;
        }
        tick = _armedTick;
        // counted under the lock, so the count always belongs to the tick that is armed now
        _readyCount.fetch_add(1);
        if (_waitMode == tick_wait_mode::sleep) {
            // the trigger thread may be waiting for this thread
            _stopped.notify_all();
            // asleep until the release. the count is stored under this lock, so the release cannot
            // fall between the check and the sleep
            _released.wait(lock, [this, tick]() {
                return _stopRequested.load() || _releasedCount.load() > tick;
            });
            if (_stopRequested.load()) {
                return std::nullopt;
            }
            return tick;
        }
    }
    // awake from here on: the release is seen within one turn of this loop
    while (_releasedCount.load() <= tick) {
        if (_stopRequested.load()) {
            return std::nullopt;
        }
        relaxProcessor();
    }
    return tick;
}

void TickTrigger::run() {
    const TimerResolutionGuard timerResolution;
    if (!raiseCurrentThreadPriority()) {
        LOG_WARN(capture, sys, "thread priority not raised thread=tick_trigger");
    }
    uint64_t tick = _clock.get_next_tick(capture_clock_t::now());
    while (!_stopRequested.load()) {
        const capture_clock_t::time_point tickTime = _clock.get_tick_time(tick);
        if (_waitMode == tick_wait_mode::sleep) {
            if (!releaseAsleep(tick, tickTime)) {
                break;
            }
        } else if (!releaseSpinning(tick, tickTime)) {
            break;
        }
        // after a stall the ticks that are already over are not released late: they are skipped
        tick = std::max(tick + 1, _clock.get_next_tick(capture_clock_t::now()));
    }
}

bool TickTrigger::releaseSpinning(uint64_t tick, capture_clock_t::time_point tickTime) {
    const capture_clock_t::time_point armTime = tickTime - ARM_LEAD;
    size_t expected = 0;
    {
        // a wait that a stop can end, however far away the tick is
        std::unique_lock<std::mutex> lock(_mutex);
        if (_stopped.wait_until(lock, armTime, [this]() {
                return _stopRequested.load();
            })) {
            return false;
        }
        _armedTick = tick;
        _hasArmedTick = true;
        // read under the lock a change of the count is made under: this tick has the count of the plan
        _armedExpected = get_expected_waiters(tick);
        expected = _armedExpected;
        _readyCount.store(0);
    }
    _armed.notify_all();
    while (capture_clock_t::now() < tickTime) {
        relaxProcessor();
    }
    // the tick is here. a thread that is not ready yet is waited for, within the limit
    const capture_clock_t::time_point lastRelease = tickTime + _maxReleaseDelay;
    bool waited = false;
    while (_readyCount.load() < expected && capture_clock_t::now() < lastRelease && !_stopRequested.load()) {
        waited = true;
        relaxProcessor();
    }
    if (_readyCount.load() < expected) {
        _unwaitedTotal.fetch_add(1);
    } else if (waited) {
        _delayedTotal.fetch_add(1);
    }
    _releasedCount.store(tick + 1);
    return true;
}

bool TickTrigger::releaseAsleep(uint64_t tick, capture_clock_t::time_point tickTime) {
    const auto isStopRequested = [this]() {
        return _stopRequested.load();
    };
    std::unique_lock<std::mutex> lock(_mutex);
    // armed at once: the capture threads have nothing to stay awake for, they sleep until the release
    _armedTick = tick;
    _hasArmedTick = true;
    _armedExpected = get_expected_waiters(tick);
    const size_t expected = _armedExpected;
    _readyCount.store(0);
    _armed.notify_all();
    if (_stopped.wait_until(lock, tickTime, isStopRequested)) {
        return false;
    }
    // the tick is here. a thread that is not ready yet is waited for, within the limit
    bool waited = false;
    if (_readyCount.load() < expected && _maxReleaseDelay.count() > 0) {
        waited = true;
        _stopped.wait_until(lock, tickTime + _maxReleaseDelay, [this, expected]() {
            return _stopRequested.load() || _readyCount.load() >= expected;
        });
        if (_stopRequested.load()) {
            return false;
        }
    }
    if (_readyCount.load() < expected) {
        _unwaitedTotal.fetch_add(1);
    } else if (waited) {
        _delayedTotal.fetch_add(1);
    }
    // stored under the lock the sleeping threads check it under: no wake-up is lost
    _releasedCount.store(tick + 1);
    _released.notify_all();
    return true;
}

uint64_t TickTrigger::get_delayed_total() const {
    return _delayedTotal.load();
}

uint64_t TickTrigger::get_unwaited_total() const {
    return _unwaitedTotal.load();
}
