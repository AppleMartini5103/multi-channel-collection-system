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
