#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "util/time/TickWaiter.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

TEST_CASE("raiseCurrentThreadPriority puts the calling thread ahead of ordinary threads") {
    bool raised = false;
    bool aheadOfOrdinary = false;
    bool unchangedWhenRefused = false;
    // on a thread of its own: the priority of the test runner's thread is left alone
    std::thread worker([&]() {
#ifdef _WIN32
        const int before = GetThreadPriority(GetCurrentThread());
        raised = raiseCurrentThreadPriority();
        const int after = GetThreadPriority(GetCurrentThread());
        // the highest priority a thread of an ordinary process can have: one step above "highest"
        aheadOfOrdinary = after == THREAD_PRIORITY_TIME_CRITICAL;
        unchangedWhenRefused = after == before;
#else
        int policyBefore = 0;
        sched_param paramBefore{};
        pthread_getschedparam(pthread_self(), &policyBefore, &paramBefore);
        raised = raiseCurrentThreadPriority();
        int policyAfter = 0;
        sched_param paramAfter{};
        pthread_getschedparam(pthread_self(), &policyAfter, &paramAfter);
        aheadOfOrdinary = (policyAfter & ~SCHED_RESET_ON_FORK) == SCHED_FIFO;
        unchangedWhenRefused = policyAfter == policyBefore;
#endif
    });
    worker.join();

    if (raised) {
        REQUIRE(aheadOfOrdinary);
    } else {
        // refused, for example without the right to real-time scheduling: the thread stays as it was
        REQUIRE(unchangedWhenRefused);
    }
#ifdef _WIN32
    // Windows needs no right for it: it must succeed
    REQUIRE(raised);
#endif
}

TEST_CASE("waitUntilTick does not return before its target") {
    const std::chrono::steady_clock::time_point target =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
    waitUntilTick(target);
    REQUIRE(std::chrono::steady_clock::now() >= target);
}

TEST_CASE("waitUntilTick returns at once for a target in the past") {
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    waitUntilTick(start - std::chrono::seconds(1));
    REQUIRE(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(50));
}
