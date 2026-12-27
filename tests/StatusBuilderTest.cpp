#include <chrono>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "component/StatusBuilder.h"

namespace {

constexpr size_t TEST_CHANNEL_COUNT = 3;

// the pipeline as it looks after every channel captured capturedTotal frames
status_input makeInput(capture_clock_t::time_point now, uint64_t capturedTotal, uint64_t verifiedTotal,
                       uint64_t rejectedTotal) {
    status_input input;
    for (size_t id = 0; id < TEST_CHANNEL_COUNT; ++id) {
        channel_status channel;
        channel.id = id;
        channel.capturedTotal = capturedTotal;
        channel.queueLength = id;
        input.pipeline.channels.push_back(channel);
    }
    input.pipeline.sync.verifiedTotal = verifiedTotal;
    input.pipeline.sync.rejectedTotal = rejectedTotal;
    input.pipeline.sync.lockedTotal = verifiedTotal - rejectedTotal;
    input.state = collector_state::running;
    input.now = now;
    return input;
}

}  // namespace

TEST_CASE("StatusBuilder carries the fixed fields and the momentary values") {
    const capture_clock_t::time_point started = capture_clock_t::now();
    StatusBuilder builder("rig-01", 30, started);
    status_input input = makeInput(started + std::chrono::seconds(20), 600, 600, 0);
    input.sensor = sensor_sample{21.5, 40.25, 0.12};
    input.pipeline.frameQueue.droppedTotal = 5;
    input.pipeline.packetQueue.droppedTotal = 7;
    input.pipeline.closedFiles = {"rig-01_20261129_021005/ch0_20261129_021005.h264"};

    const collector_status status = builder.build(input);
    REQUIRE(status.collectorId == "rig-01");
    REQUIRE(status.targetFps == 30);
    REQUIRE(status.state == collector_state::running);
    REQUIRE(status.timestamp.size() == 23);
    REQUIRE(status.channels.size() == TEST_CHANNEL_COUNT);
    REQUIRE(status.channels[2].id == 2);
    REQUIRE(status.channels[2].queueLength == 2);
    REQUIRE(status.sensor.has_value());
    REQUIRE(status.sensor->humidity == 40.25);
    REQUIRE(status.droppedFrames == 5);
    REQUIRE(status.droppedPackets == 7);
    REQUIRE(status.storedFiles == input.pipeline.closedFiles);
}

TEST_CASE("StatusBuilder measures fps over the time since the previous status") {
    const capture_clock_t::time_point started = capture_clock_t::now();
    StatusBuilder builder("rig-01", 30, started);

    const collector_status first = builder.build(makeInput(started + std::chrono::seconds(20), 600, 600, 0));
    REQUIRE(first.channels[0].fps == Catch::Approx(30.0));

    // 250 more frames in the next 10 seconds: 25 fps, whatever the average since the start is
    const collector_status second = builder.build(makeInput(started + std::chrono::seconds(30), 850, 850, 0));
    REQUIRE(second.channels[0].fps == Catch::Approx(25.0));
    REQUIRE(second.channels[2].fps == Catch::Approx(25.0));
}

TEST_CASE("StatusBuilder reports zero fps when no time has passed") {
    const capture_clock_t::time_point started = capture_clock_t::now();
    StatusBuilder builder("rig-01", 30, started);
    const collector_status status = builder.build(makeInput(started, 10, 10, 0));
    REQUIRE(status.channels[0].fps == 0.0);
}

TEST_CASE("StatusBuilder calls a period locked only when sets were verified and none failed") {
    const capture_clock_t::time_point started = capture_clock_t::now();
    StatusBuilder builder("rig-01", 30, started);

    status_input clean = makeInput(started + std::chrono::seconds(20), 600, 600, 0);
    clean.periodWorstOffset = std::chrono::microseconds(410);
    const collector_status first = builder.build(clean);
    REQUIRE(first.locked);
    REQUIRE(first.maxOffsetMs == Catch::Approx(0.41));
    REQUIRE(first.rejectedSets == 0);

    // one set failed in this period
    status_input failed = makeInput(started + std::chrono::seconds(40), 1200, 1200, 1);
    failed.periodWorstOffset = std::chrono::microseconds(4116);
    const collector_status second = builder.build(failed);
    REQUIRE_FALSE(second.locked);
    REQUIRE(second.maxOffsetMs == Catch::Approx(4.116));
    REQUIRE(second.rejectedSets == 1);

    // the failure stays in the running total, but this period was clean again
    status_input recovered = makeInput(started + std::chrono::seconds(60), 1800, 1800, 1);
    recovered.periodWorstOffset = std::chrono::microseconds(300);
    const collector_status third = builder.build(recovered);
    REQUIRE(third.locked);
    REQUIRE(third.rejectedSets == 1);
}

TEST_CASE("StatusBuilder reports 0.00 and not locked when nothing was verified in the period") {
    const capture_clock_t::time_point started = capture_clock_t::now();
    StatusBuilder builder("rig-01", 30, started);
    builder.build(makeInput(started + std::chrono::seconds(20), 600, 600, 0));

    status_input idle = makeInput(started + std::chrono::seconds(40), 600, 600, 0);
    idle.state = collector_state::stopped;
    idle.periodWorstOffset = std::chrono::microseconds(900);
    const collector_status status = builder.build(idle);
    REQUIRE(status.state == collector_state::stopped);
    REQUIRE_FALSE(status.locked);
    REQUIRE(status.maxOffsetMs == 0.0);
    REQUIRE(status.channels[0].fps == 0.0);
}

TEST_CASE("StatusBuilder counts from zero when the totals of the pipeline start over") {
    const capture_clock_t::time_point started = capture_clock_t::now();
    StatusBuilder builder("rig-01", 30, started);
    builder.build(makeInput(started + std::chrono::seconds(20), 600, 600, 2));

    const collector_status status = builder.build(makeInput(started + std::chrono::seconds(30), 300, 300, 0));
    REQUIRE(status.channels[0].fps == Catch::Approx(30.0));
    REQUIRE(status.locked);
}

TEST_CASE("StatusBuilder carries the storing state and the write failures of every channel") {
    const capture_clock_t::time_point started = capture_clock_t::now();
    StatusBuilder builder("rig-01", 30, started);
    status_input input = makeInput(started + std::chrono::seconds(20), 600, 600, 0);
    input.pipeline.channels[1].storing = false;
    input.pipeline.channels[1].writeFailureTotal = 17;

    const collector_status status = builder.build(input);
    REQUIRE(status.channels[0].storing);
    REQUIRE(status.channels[0].writeFailures == 0);
    REQUIRE_FALSE(status.channels[1].storing);
    REQUIRE(status.channels[1].writeFailures == 17);
}
