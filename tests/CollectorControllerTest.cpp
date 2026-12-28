#include <cstdint>

#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include "app/CollectorController.h"

// integration: the controller with the real file source, encoder and storage on small sample videos

namespace {

constexpr std::chrono::seconds WAIT_LIMIT(20);
constexpr std::chrono::milliseconds POLL_PERIOD(20);
constexpr size_t CONFIGURED_CHANNELS = 4;

class TempDirectory {
public:
    explicit TempDirectory(const std::string& name)
        : _path(std::filesystem::temp_directory_path() / name) {
        std::error_code ignored;
        std::filesystem::remove_all(_path, ignored);
        std::filesystem::create_directories(_path, ignored);
    }

    ~TempDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(_path, ignored);
    }

    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;

    const std::filesystem::path& get_path() const {
        return _path;
    }

private:
    std::filesystem::path _path;
};

// four looping file channels, so that a run lasts until it is stopped
app_config makeConfig(const std::filesystem::path& outputDir, bool loop) {
    app_config config;
    config.collectorId = "controller-test";
    config.decoderThreads = 1;
    config.encoderPreset = "ultrafast";
    config.encoderZeroLatency = true;
    config.outputDir = outputDir;
    config.segmentSeconds = 1;
    for (size_t index = 0; index < CONFIGURED_CHANNELS; ++index) {
        channel_config channel;
        channel.path = std::string(TEST_DATA_DIR) + "/video/sample_320x240_30fps_2s.mp4";
        channel.loop = loop;
        config.channels.push_back(channel);
    }
    return config;
}

// waits until the running pipeline has verified at least this many sets
bool waitForVerified(const CollectorController& controller, uint64_t count) {
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + WAIT_LIMIT;
    while (controller.get_pipeline_status().sync.verifiedTotal < count) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(POLL_PERIOD);
    }
    return true;
}

template <typename Condition>
bool waitUntil(Condition condition) {
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + WAIT_LIMIT;
    while (!condition()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(POLL_PERIOD);
    }
    return true;
}

size_t countSessions(const std::filesystem::path& outputDir) {
    size_t count = 0;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(outputDir)) {
        if (entry.is_directory()) {
            count += 1;
        }
    }
    return count;
}

}  // namespace

TEST_CASE("CollectorController reports a stopped collector before the first start") {
    TempDirectory directory("collector_controller_idle");
    CollectorController controller(makeConfig(directory.get_path(), true));
    REQUIRE_FALSE(controller.isRunning());
    REQUIRE_FALSE(controller.hasEnded());
    REQUIRE(controller.get_channel_count() == CONFIGURED_CHANNELS);

    const status_input input = controller.makeStatusInput();
    REQUIRE(input.state == collector_state::stopped);
    // the channels the collector is set to are named even though nothing was captured
    REQUIRE(input.pipeline.channels.size() == CONFIGURED_CHANNELS);
    REQUIRE(input.pipeline.channels[3].id == 3);
    REQUIRE(input.pipeline.channels[3].capturedTotal == 0);
    // stopping what is not running is not an error
    REQUIRE(controller.stop().ok);
}

TEST_CASE("CollectorController stops and starts again into a new session folder") {
    TempDirectory directory("collector_controller_restart");
    CollectorController controller(makeConfig(directory.get_path(), true));

    REQUIRE(controller.start());
    REQUIRE(controller.isRunning());
    REQUIRE_FALSE(controller.start());
    REQUIRE(waitForVerified(controller, 10));
    REQUIRE(controller.makeStatusInput().state == collector_state::running);

    const pipeline_result first = controller.stop();
    INFO("error=" << first.error);
    REQUIRE(first.ok);
    REQUIRE_FALSE(controller.isRunning());
    const status_input stopped = controller.makeStatusInput();
    REQUIRE(stopped.state == collector_state::stopped);
    // the totals of the run that ended stay readable
    REQUIRE(stopped.pipeline.sync.verifiedTotal >= 10);
    REQUIRE(stopped.pipeline.channels.size() == CONFIGURED_CHANNELS);

    // the session folder carries the start time to the second: the next start must not reuse it
    std::this_thread::sleep_for(std::chrono::milliseconds(1100));
    REQUIRE(controller.start());
    REQUIRE(waitForVerified(controller, 10));
    REQUIRE(controller.stop().ok);
    REQUIRE(countSessions(directory.get_path()) == 2);
}

TEST_CASE("CollectorController changes the channel count for the next start") {
    TempDirectory directory("collector_controller_channels");
    CollectorController controller(makeConfig(directory.get_path(), true));

    // outside 3 to 4, or more than the configuration has
    REQUIRE_FALSE(controller.set_channel_count(2));
    REQUIRE_FALSE(controller.set_channel_count(5));
    REQUIRE(controller.get_channel_count() == CONFIGURED_CHANNELS);

    REQUIRE(controller.set_channel_count(3));
    REQUIRE(controller.makeStatusInput().pipeline.channels.size() == 3);
    REQUIRE(controller.start());
    REQUIRE(waitForVerified(controller, 10));
    const pipeline_status status = controller.get_pipeline_status();
    REQUIRE(status.channels.size() == 3);
    REQUIRE(status.sync.lockedTotal > 0);
    REQUIRE(controller.stop().ok);
}

TEST_CASE("CollectorController changes the channel count of a running collector in the same session folder") {
    TempDirectory directory("collector_controller_live_channels");
    CollectorController controller(makeConfig(directory.get_path(), true));
    REQUIRE(controller.start());
    REQUIRE(waitForVerified(controller, 10));

    // four to three: the pipeline goes on, with three channels from the request on
    REQUIRE(controller.set_channel_count(3));
    REQUIRE(controller.isRunning());
    REQUIRE(controller.get_channel_count() == 3);
    REQUIRE(controller.get_pipeline_status().channels.size() == 3);
    REQUIRE(controller.makeStatusInput().pipeline.channels.size() == 3);
    const uint64_t verifiedAtThree = controller.get_pipeline_status().sync.verifiedTotal;
    REQUIRE(waitForVerified(controller, verifiedAtThree + 30));
    // what the three channels counted before is still there: nothing was started anew
    REQUIRE(controller.makeStatusInput().pipeline.channels[0].capturedTotal >= verifiedAtThree);

    // three to four: the status names four channels at once, the fourth comes when its source is open
    REQUIRE(controller.set_channel_count(4));
    REQUIRE(controller.get_channel_count() == 4);
    const status_input coming = controller.makeStatusInput();
    REQUIRE(coming.pipeline.channels.size() == 4);
    REQUIRE(coming.pipeline.channels[3].id == 3);
    REQUIRE(coming.pipeline.channels[0].capturedTotal >= verifiedAtThree);
    REQUIRE(waitUntil([&controller]() {
        return controller.get_pipeline_status().channels.size() == 4;
    }));
    const uint64_t capturedAtFour = controller.get_pipeline_status().channels[3].capturedTotal;
    REQUIRE(waitUntil([&controller, capturedAtFour]() {
        return controller.get_pipeline_status().channels[3].capturedTotal >= capturedAtFour + 30;
    }));
    REQUIRE_FALSE(controller.takeChannelChangeFailure());

    const pipeline_result result = controller.stop();
    INFO("error=" << result.error);
    REQUIRE(result.ok);
    const pipeline_status status = controller.get_pipeline_status();
    INFO("locked=" << status.sync.lockedTotal << " rejected=" << status.sync.rejectedTotal);
    // a change that stopped and started the pipeline would have made a second folder
    REQUIRE(countSessions(directory.get_path()) == 1);
    REQUIRE(status.sync.rejectedTotal <= 3);
    REQUIRE(status.sync.lockedTotal >= 60);
}

TEST_CASE("CollectorController goes back to three channels when the source of the fourth cannot be opened") {
    TempDirectory directory("collector_controller_bad_fourth");
    app_config config = makeConfig(directory.get_path(), true);
    config.channels[3].path = std::string(TEST_DATA_DIR) + "/video/no_such_file.mp4";
    CollectorController controller(config);
    REQUIRE(controller.set_channel_count(3));
    REQUIRE(controller.start());
    REQUIRE(waitForVerified(controller, 10));

    // taken: whether the source opens is known later, on the thread of the new channel
    REQUIRE(controller.set_channel_count(4));
    REQUIRE(waitUntil([&controller]() {
        return controller.takeChannelChangeFailure();
    }));
    REQUIRE_FALSE(controller.takeChannelChangeFailure());
    REQUIRE(controller.get_channel_count() == 3);
    REQUIRE(controller.makeStatusInput().pipeline.channels.size() == 3);
    // the three channels were not touched
    REQUIRE(controller.isRunning());
    REQUIRE_FALSE(controller.hasEnded());
    const uint64_t verified = controller.get_pipeline_status().sync.verifiedTotal;
    REQUIRE(waitForVerified(controller, verified + 20));
    REQUIRE(controller.stop().ok);
    REQUIRE(countSessions(directory.get_path()) == 1);
}

TEST_CASE("CollectorController keeps its channel count when the running pipeline does not take the change") {
    TempDirectory directory("collector_controller_refused_change");
    app_config config = makeConfig(directory.get_path(), true);
    CollectorController controller(config);
    REQUIRE(controller.start());
    REQUIRE(waitForVerified(controller, 5));
    // the same count is no change
    REQUIRE(controller.set_channel_count(4));
    REQUIRE(controller.get_channel_count() == 4);
    REQUIRE(controller.stop().ok);
    // a pipeline that has ended takes no change, the next start does
    REQUIRE(controller.set_channel_count(3));
    REQUIRE(controller.get_channel_count() == 3);
}

TEST_CASE("CollectorController notices a pipeline that ended on its own") {
    TempDirectory directory("collector_controller_ended");
    // without looping the 2 second samples end, and with them the run
    CollectorController controller(makeConfig(directory.get_path(), false));
    REQUIRE(controller.start());

    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + WAIT_LIMIT;
    while (!controller.hasEnded() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(POLL_PERIOD);
    }
    REQUIRE(controller.hasEnded());
    REQUIRE(controller.makeStatusInput().state == collector_state::stopped);
    REQUIRE(controller.stop().ok);
    REQUIRE_FALSE(controller.hasEnded());
    REQUIRE_FALSE(controller.isRunning());
}

TEST_CASE("CollectorController refuses to start with a source it cannot open") {
    TempDirectory directory("collector_controller_missing");
    app_config config = makeConfig(directory.get_path(), true);
    config.channels[1].path = "no_such_directory/no_such_video.mp4";
    CollectorController controller(config);
    // the pipeline starts its threads, the capture thread then fails to open the file
    if (controller.start()) {
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + WAIT_LIMIT;
        while (!controller.hasEnded() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(POLL_PERIOD);
        }
        REQUIRE(controller.hasEnded());
        REQUIRE_FALSE(controller.stop().ok);
    }
    REQUIRE_FALSE(controller.isRunning());
}

TEST_CASE("CollectorController collects without storing when the disk is at the limit from the start") {
    TempDirectory directory("collector_controller_disk_limit");
    app_config config = makeConfig(directory.get_path(), true);
    // the disk of the test folder is used by 1 percent or more, so this limit is reached at once
    config.diskUsageStopPercent = 1;
    CollectorController controller(config);

    REQUIRE(controller.start());
    REQUIRE(waitForVerified(controller, 30));
    const status_input input = controller.makeStatusInput();
    REQUIRE(input.state == collector_state::running);
    for (const channel_status& channel : input.pipeline.channels) {
        CAPTURE(channel.id);
        REQUIRE_FALSE(channel.storing);
        REQUIRE(channel.writeFailureTotal > 0);
    }
    REQUIRE(controller.stop().ok);

    REQUIRE(countSessions(directory.get_path()) == 1);
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::recursive_directory_iterator(directory.get_path())) {
        CAPTURE(entry.path().string());
        REQUIRE(entry.path().extension() != ".h264");
        REQUIRE(entry.path().filename().string().rfind("sensor_", 0) != 0);
    }
}

TEST_CASE("CollectorController stores as before when the disk limit is turned off") {
    TempDirectory directory("collector_controller_disk_limit_off");
    app_config config = makeConfig(directory.get_path(), true);
    config.diskUsageStopPercent = 0;
    CollectorController controller(config);

    REQUIRE(controller.start());
    REQUIRE(waitForVerified(controller, 30));
    for (const channel_status& channel : controller.makeStatusInput().pipeline.channels) {
        REQUIRE(channel.storing);
    }
    REQUIRE(controller.stop().ok);
    size_t videoFiles = 0;
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::recursive_directory_iterator(directory.get_path())) {
        videoFiles += entry.path().extension() == ".h264" ? 1 : 0;
    }
    REQUIRE(videoFiles >= CONFIGURED_CHANNELS);
}
