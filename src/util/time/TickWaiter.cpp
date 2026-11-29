#include "util/time/TickWaiter.h"

#include <thread>

#if defined(_MSC_VER) || defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

#ifdef _WIN32
#include <windows.h>

#include <timeapi.h>
#endif

namespace {

// the last stretch before the target is spent yielding instead of sleeping. with a 1 ms timer
// a sleep can still end up to about 1 ms late; twice that keeps the wake-up on the target
constexpr std::chrono::microseconds YIELD_STRETCH(2000);

#ifdef _WIN32
constexpr UINT TIMER_PERIOD_MS = 1;
#endif

}  // namespace

TimerResolutionGuard::TimerResolutionGuard()
    : _raised(false) {
#ifdef _WIN32
    _raised = timeBeginPeriod(TIMER_PERIOD_MS) == TIMERR_NOERROR;
#endif
}

TimerResolutionGuard::~TimerResolutionGuard() {
#ifdef _WIN32
    if (_raised) {
        timeEndPeriod(TIMER_PERIOD_MS);
    }
#endif
}

bool raiseCurrentThreadPriority() {
#ifdef _WIN32
    return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST) != 0;
#else
    return true;
#endif
}

void waitUntilTick(std::chrono::steady_clock::time_point target) {
    const std::chrono::steady_clock::time_point sleepEnd = target - YIELD_STRETCH;
    if (std::chrono::steady_clock::now() < sleepEnd) {
        std::this_thread::sleep_until(sleepEnd);
    }
    while (std::chrono::steady_clock::now() < target) {
        std::this_thread::yield();
    }
}

void relaxProcessor() {
#if defined(_MSC_VER) || defined(__x86_64__) || defined(__i386__)
    _mm_pause();
#else
    std::this_thread::yield();
#endif
}
