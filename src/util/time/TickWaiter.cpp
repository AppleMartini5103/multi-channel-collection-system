#include "util/time/TickWaiter.h"

#include <thread>

#if defined(_MSC_VER) || defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#endif

#ifdef _WIN32
#include <windows.h>

#include <timeapi.h>
#else
#include <pthread.h>
#include <sched.h>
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
    // the highest priority a thread of an ordinary process can have. "highest" was not enough: other
    // threads of the system run above it, and a capture thread that had been signalled
    // was at times not running 10 ms later. measured side by side for 30 minutes: 12 such misses at
    // "highest", one at "time critical". a file channel only waits and stamps here, its decoding runs on
    // the read-ahead thread and the encoding on its own threads, all at the ordinary priority. the
    // colour conversion of a camera and the decoding of a stream do run on this thread
    return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL) != 0;
#else
    // real-time scheduling at its lowest priority: that is already ahead of every ordinary thread,
    // which is all the capture threads need against the decoders and the encoders. threads started
    // from here on fall back to the ordinary policy, so a decoder opened later does not inherit it.
    // refused without the rtprio limit or CAP_SYS_NICE; the thread then stays as it is
    sched_param param{};
    param.sched_priority = sched_get_priority_min(SCHED_FIFO);
    return pthread_setschedparam(pthread_self(), SCHED_FIFO | SCHED_RESET_ON_FORK, &param) == 0;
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
