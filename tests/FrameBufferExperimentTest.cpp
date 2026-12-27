#include <cstdint>
#include <cstring>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>

#include <psapi.h>
#else
#include <sys/resource.h>
#endif

#include <catch2/catch_test_macros.hpp>

#include "util/BufferPool.h"
#include "util/time/TickWaiter.h"

namespace {

using buffer_t = std::vector<uint8_t>;

constexpr int CHANNELS = 4;         // the channels of the assignment
constexpr int PICTURES = 300;       // 10 s at 30 fps
constexpr size_t LIVE_BUFFERS = 8;  // the default of queue.frame_sets: pictures of a channel alive at once
constexpr std::chrono::microseconds PERIOD{33333};

struct picture_size {
    const char* name;
    size_t width;
    size_t height;
};

enum class buffer_mode {
    fresh,
    reused,
    pooled
};

// page faults of this process since it started
uint64_t readPageFaults() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    counters.cb = sizeof(counters);
    return GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)) != 0 ? counters.PageFaultCount : 0;
#else
    rusage usage{};
    return getrusage(RUSAGE_SELF, &usage) == 0 ? static_cast<uint64_t>(usage.ru_minflt + usage.ru_majflt) : 0;
#endif
}

struct timing {
    std::vector<int64_t> nanos;  // one entry per picture
};

// what a reader does for one picture today: a new zero-filled buffer, then the planes copied in.
// the buffer lives until LIVE_BUFFERS later ones exist, as a picture lives while it is queued
void runFresh(const buffer_t& source, timing& result) {
    std::deque<std::shared_ptr<const buffer_t>> live;
    std::chrono::steady_clock::time_point next = std::chrono::steady_clock::now();
    for (int index = 0; index < PICTURES; ++index) {
        next += PERIOD;
        std::this_thread::sleep_until(next);
        const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
        std::shared_ptr<buffer_t> pixels = std::make_shared<buffer_t>(source.size());
        std::memcpy(pixels->data(), source.data(), source.size());
        live.push_back(std::move(pixels));
        if (live.size() > LIVE_BUFFERS) {
            live.pop_front();
        }
        result.nanos.push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - before).count());
    }
}

// the least a pool could cost: the same copy into one of LIVE_BUFFERS buffers that already exist
void runReused(const buffer_t& source, timing& result) {
    std::vector<buffer_t> pool(LIVE_BUFFERS, buffer_t(source.size(), 1));
    std::chrono::steady_clock::time_point next = std::chrono::steady_clock::now();
    for (int index = 0; index < PICTURES; ++index) {
        next += PERIOD;
        std::this_thread::sleep_until(next);
        const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
        buffer_t& pixels = pool[static_cast<size_t>(index) % LIVE_BUFFERS];
        std::memcpy(pixels.data(), source.data(), source.size());
        result.nanos.push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - before).count());
    }
}

// the pool of the program: a buffer comes back through the deleter of its last owner, as a picture
// does. the limit is the one a file channel gets with the default settings (design 4.18)
void runPooled(const buffer_t& source, timing& result) {
    constexpr size_t IDLE_LIMIT = 15;
    BufferPool pool(IDLE_LIMIT);
    std::deque<std::shared_ptr<const buffer_t>> live;
    std::chrono::steady_clock::time_point next = std::chrono::steady_clock::now();
    for (int index = 0; index < PICTURES; ++index) {
        next += PERIOD;
        std::this_thread::sleep_until(next);
        const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
        std::shared_ptr<buffer_t> pixels = pool.acquire(source.size());
        std::memcpy(pixels->data(), source.data(), source.size());
        live.push_back(std::move(pixels));
        if (live.size() > LIVE_BUFFERS) {
            live.pop_front();
        }
        result.nanos.push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - before).count());
    }
}

void report(const char* size, const char* mode, uint64_t pageFaults, std::vector<timing>& timings) {
    std::vector<int64_t> all;
    for (const timing& one : timings) {
        all.insert(all.end(), one.nanos.begin(), one.nanos.end());
    }
    std::sort(all.begin(), all.end());
    int64_t sum = 0;
    for (const int64_t value : all) {
        sum += value;
    }
    const size_t count = all.size();
    std::cout << "[experiment] size=" << size << " mode=" << mode << " pictures=" << count
              << " mean_us=" << sum / static_cast<int64_t>(count) / 1000 << " p50_us=" << all[count / 2] / 1000
              << " p99_us=" << all[count * 99 / 100] / 1000 << " worst_us=" << all[count - 1] / 1000
              << " page_faults_per_picture=" << pageFaults / count << std::endl;
}

}  // namespace

// not a check: prints what a new buffer for every picture costs against buffers that are used
// again: a ring that is filled in turn (the least reuse can cost) and the pool of the program.
// four threads make one picture each every 1/30 s, as four channels do. the page faults are
// those of the whole process during the run, the first filling of the reused buffers included.
// run with "[experiment][allocation]"
TEST_CASE("a new buffer for every picture against buffers used again", "[.][experiment][allocation]") {
    const TimerResolutionGuard timer;
    for (const picture_size& size : {picture_size{"1920x1080", 1920, 1080}, picture_size{"3840x2160", 3840, 2160}}) {
        const buffer_t source(size.width * size.height * 3 / 2, 7);  // one I420 picture
        for (const buffer_mode mode : {buffer_mode::fresh, buffer_mode::reused, buffer_mode::pooled, buffer_mode::fresh,
                                       buffer_mode::reused, buffer_mode::pooled}) {
            const uint64_t faultsBefore = readPageFaults();
            std::vector<timing> timings(CHANNELS);
            std::vector<std::thread> threads;
            for (int channel = 0; channel < CHANNELS; ++channel) {
                timing& result = timings[static_cast<size_t>(channel)];
                result.nanos.reserve(PICTURES);
                threads.emplace_back([&source, &result, mode] {
                    if (mode == buffer_mode::fresh) {
                        runFresh(source, result);
                    } else if (mode == buffer_mode::reused) {
                        runReused(source, result);
                    } else {
                        runPooled(source, result);
                    }
                });
            }
            for (std::thread& thread : threads) {
                thread.join();
            }
            const char* const name = mode == buffer_mode::fresh    ? "new_buffer"
                                     : mode == buffer_mode::reused ? "reused_buffer"
                                                                   : "pooled_buffer";
            report(size.name, name, readPageFaults() - faultsBefore, timings);
        }
    }
}
