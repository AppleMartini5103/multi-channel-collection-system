#include <cstddef>
#include <cstdint>

#include <chrono>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "model/CaptureLimits.h"
#include "pipeline/SyncVerifier.h"

namespace {

using std::chrono::microseconds;

capture_clock_t::time_point baseTime() {
    return capture_clock_t::time_point(std::chrono::seconds(1000));
}

// one frame per offset. channel index = position in the list
frame_set makeSet(uint64_t tick, const std::vector<microseconds>& offsets) {
    frame_set set;
    set.tick = tick;
    for (size_t channel = 0; channel < offsets.size(); ++channel) {
        video_frame frame;
        frame.channel = channel;
        frame.tick = tick;
        frame.timestamp = baseTime() + offsets[channel];
        set.frames.push_back(frame);
    }
    return set;
}

}  // namespace

TEST_CASE("SyncVerifier locks a set whose spread is inside the tolerance") {
    SyncVerifier verifier(SYNC_TOLERANCE);
    const frame_set set = makeSet(7, {microseconds(0), microseconds(300), microseconds(1800), microseconds(900)});

    const sync_result result = verifier.verify(set, 4);
    REQUIRE(result.verdict == sync_verdict::locked);
    REQUIRE(result.maxOffset == microseconds(1800));
}

TEST_CASE("SyncVerifier treats a spread of exactly the tolerance as locked") {
    SyncVerifier verifier(SYNC_TOLERANCE);
    const frame_set set = makeSet(1, {microseconds(0), microseconds(2000), microseconds(1000)});
    REQUIRE(verifier.verify(set, 3).verdict == sync_verdict::locked);
}

TEST_CASE("SyncVerifier rejects a set one microsecond over the tolerance") {
    SyncVerifier verifier(SYNC_TOLERANCE);
    const frame_set set = makeSet(1, {microseconds(0), microseconds(2001), microseconds(1000)});

    const sync_result result = verifier.verify(set, 3);
    REQUIRE(result.verdict == sync_verdict::offset_exceeded);
    REQUIRE(result.maxOffset == microseconds(2001));
}

TEST_CASE("SyncVerifier rejects a set with a missing channel") {
    SyncVerifier verifier(SYNC_TOLERANCE);
    const frame_set set = makeSet(1, {microseconds(0), microseconds(100), microseconds(200)});
    REQUIRE(verifier.verify(set, 4).verdict == sync_verdict::incomplete_set);
}

TEST_CASE("SyncVerifier rejects a set that carries the same channel twice") {
    SyncVerifier verifier(SYNC_TOLERANCE);
    frame_set set = makeSet(1, {microseconds(0), microseconds(100), microseconds(200)});
    set.frames[2].channel = 1;
    REQUIRE(verifier.verify(set, 3).verdict == sync_verdict::incomplete_set);
}

TEST_CASE("SyncVerifier rejects a frame that belongs to another tick") {
    SyncVerifier verifier(SYNC_TOLERANCE);
    frame_set set = makeSet(5, {microseconds(0), microseconds(100), microseconds(200)});
    set.frames[1].tick = 4;
    REQUIRE(verifier.verify(set, 3).verdict == sync_verdict::tick_mismatch);
}

TEST_CASE("SyncVerifier keeps the running totals and the worst offset") {
    SyncVerifier verifier(SYNC_TOLERANCE);
    verifier.verify(makeSet(1, {microseconds(0), microseconds(500), microseconds(100)}), 3);
    verifier.verify(makeSet(2, {microseconds(0), microseconds(9000), microseconds(100)}), 3);
    verifier.verify(makeSet(3, {microseconds(0), microseconds(700), microseconds(100)}), 3);

    const sync_stats stats = verifier.get_stats();
    REQUIRE(stats.verifiedTotal == 3);
    REQUIRE(stats.lockedTotal == 2);
    REQUIRE(stats.rejectedTotal == 1);
    REQUIRE(stats.lastOffset == microseconds(700));
    REQUIRE(stats.worstOffset == microseconds(9000));
    REQUIRE(stats.lastLocked);
}
