#include <cstddef>
#include <cstdint>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "encoder/X264Encoder.h"
#include "pipeline/CapturePipeline.h"

namespace {

constexpr int START_TEST_WIDTH = 320;
constexpr int START_TEST_HEIGHT = 240;
constexpr int START_TEST_FPS = 30;
constexpr size_t START_TEST_CHANNEL_COUNT = 3;
constexpr uint64_t START_TEST_SETS = 20;
// a test that waits for the pipeline gives up after this long instead of hanging
constexpr std::chrono::seconds START_TEST_WAIT_LIMIT(20);

// how a fake source behaves at the start of a run
struct start_behaviour {
    bool live = false;                            // a camera or a stream: delivers at its own pace
    std::chrono::milliseconds openDelay{0};       // how long open() takes
    std::chrono::milliseconds firstReadDelay{0};  // how long the first read() takes
    std::chrono::milliseconds readDelay{0};       // how long every later read() takes
    bool firstReadFails = false;                  // the first read() answers a failure
    uint64_t retriesBeforeFirstPicture = 0;       // the first reads answer "retry"
};

// what a test can see of a source after the pipeline took it over
struct start_counters {
    std::atomic<uint64_t> readTotal{0};
    std::atomic<uint64_t> pictureTotal{0};
};

class StartFakeSource final : public IVideoSource {
public:
    StartFakeSource(std::shared_ptr<start_counters> counters, const start_behaviour& behaviour)
        : _counters(std::move(counters))
        , _behaviour(behaviour)
        , _opened(false) {
    }

    const char* get_name() const override {
        return "start_fake";
    }

    bool is_live() const override {
        return _behaviour.live;
    }

    bool open() override {
        std::this_thread::sleep_for(_behaviour.openDelay);
        _opened = true;
        return true;
    }

    std::optional<video_source_info> get_info() const override {
        if (!_opened) {
            return std::nullopt;
        }
        video_source_info info;
        info.width = START_TEST_WIDTH;
        info.height = START_TEST_HEIGHT;
        info.nominalFps = START_TEST_FPS;
        return info;
    }

    video_read_result read() override {
        const uint64_t call = _counters->readTotal.fetch_add(1);
        video_read_result result;
        if (call < _behaviour.retriesBeforeFirstPicture) {
            result.status = video_read_status::retry;
            return result;
        }
        const bool first = _counters->pictureTotal.load() == 0;
        std::this_thread::sleep_for(first ? _behaviour.firstReadDelay : _behaviour.readDelay);
        if (first && _behaviour.firstReadFails) {
            result.status = video_read_status::failed;
            return result;
        }
        _counters->pictureTotal.fetch_add(1);
        const size_t lumaSize = static_cast<size_t>(START_TEST_WIDTH) * START_TEST_HEIGHT;
        result.status = video_read_status::ok;
        result.picture.width = START_TEST_WIDTH;
        result.picture.height = START_TEST_HEIGHT;
        result.picture.pixels = std::make_shared<const std::vector<uint8_t>>(lumaSize * 3 / 2, uint8_t{128});
        return result;
    }

    void close() override {
        _opened = false;
    }

private:
    std::shared_ptr<start_counters> _counters;
    start_behaviour _behaviour;
    bool _opened;
};

class StartTempDirectory {
public:
    explicit StartTempDirectory(const std::string& name)
        : _path(std::filesystem::temp_directory_path() / name) {
        std::error_code ignored;
        std::filesystem::remove_all(_path, ignored);
        std::filesystem::create_directories(_path, ignored);
    }

    ~StartTempDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(_path, ignored);
    }

    StartTempDirectory(const StartTempDirectory&) = delete;
    StartTempDirectory& operator=(const StartTempDirectory&) = delete;

    const std::filesystem::path& get_path() const {
        return _path;
    }

private:
    std::filesystem::path _path;
};

pipeline_config makeStartConfig(const std::filesystem::path& outputRoot) {
    pipeline_config config;
    config.collectorId = "test";
    config.fps = START_TEST_FPS;
    config.encoderPreset = "ultrafast";
    config.encoderZeroLatency = true;
    config.encoderThreads = 1;
    config.frameQueueCapacity = START_TEST_CHANNEL_COUNT * 8;
    config.packetQueueCapacity = 64;
    config.outputRoot = outputRoot;
    config.segmentSeconds = 1;
    config.cutMode = segment_cut_mode::force_keyframe;
    config.drainLimit = std::chrono::seconds(10);
    return config;
}

std::unique_ptr<IEncoder> makeStartEncoder() {
    return std::make_unique<X264Encoder>();
}

struct start_run {
    std::vector<std::shared_ptr<start_counters>> counters;
    pipeline_result result;
    pipeline_status status;
    bool reachedSets = false;
};

// runs the pipeline over the given sources until START_TEST_SETS sets were encoded, then stops it
start_run runUntilSets(const std::string& directoryName, const std::vector<start_behaviour>& behaviours) {
    start_run run;
    StartTempDirectory directory(directoryName);
    std::vector<std::unique_ptr<IVideoSource>> sources;
    for (const start_behaviour& behaviour : behaviours) {
        run.counters.push_back(std::make_shared<start_counters>());
        sources.push_back(std::make_unique<StartFakeSource>(run.counters.back(), behaviour));
    }
    CapturePipeline pipeline(makeStartConfig(directory.get_path()), std::move(sources), makeStartEncoder);
    if (!pipeline.start()) {
        return run;
    }
    const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + START_TEST_WAIT_LIMIT;
    while (pipeline.get_status().encodedSetTotal < START_TEST_SETS && std::chrono::steady_clock::now() < limit) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    run.reachedSets = pipeline.get_status().encodedSetTotal >= START_TEST_SETS;
    pipeline.requestStop();
    run.result = pipeline.wait();
    run.status = pipeline.get_status();
    return run;
}

}  // namespace

TEST_CASE("CapturePipeline starts the ticks only when every channel holds its first picture") {
    // one channel needs far longer for its first picture than a tick lasts, as a camera does
    std::vector<start_behaviour> behaviours(START_TEST_CHANNEL_COUNT);
    behaviours[1].firstReadDelay = std::chrono::milliseconds(500);

    const start_run run = runUntilSets("collector_start_first_picture", behaviours);

    REQUIRE(run.reachedSets);
    REQUIRE(run.result.ok);
    // no tick passed while that picture was on its way: the first set is already whole
    REQUIRE(run.status.sync.rejectedTotal == 0);
    REQUIRE(run.status.channels[1].skippedTickTotal == 0);
    REQUIRE(run.status.unwaitedTickTotal == 0);
}

TEST_CASE("CapturePipeline reads a live source on while another channel is still opening") {
    // channel 0 is live and delivers every 5 ms; channel 2 needs 600 ms to open
    std::vector<start_behaviour> behaviours(START_TEST_CHANNEL_COUNT);
    behaviours[0].live = true;
    behaviours[0].readDelay = std::chrono::milliseconds(5);
    behaviours[2].openDelay = std::chrono::milliseconds(600);

    const start_run run = runUntilSets("collector_start_live_drain", behaviours);

    REQUIRE(run.reachedSets);
    REQUIRE(run.result.ok);
    REQUIRE(run.status.sync.rejectedTotal == 0);
    // the live channel was read all through the wait and those pictures were dropped: far more
    // pictures left the source than frames were captured. a sleep of 5 ms lasts up to 16 ms where the
    // timer of the system is coarse, so 600 ms hold at least 37 reads: 20 is asked for
    const uint64_t liveRead = run.counters[0]->pictureTotal.load();
    const uint64_t liveCaptured = run.status.channels[0].capturedTotal;
    REQUIRE(liveRead >= liveCaptured + 20);
    // a source that is not live is not read on: nothing of a file is thrown away.
    // one picture may be in hand beyond the captured ones when the run stops
    const uint64_t fileRead = run.counters[1]->pictureTotal.load();
    const uint64_t fileCaptured = run.status.channels[1].capturedTotal;
    REQUIRE(fileRead <= fileCaptured + 1);
}

TEST_CASE("CapturePipeline waits for a first picture through the retries of a source") {
    std::vector<start_behaviour> behaviours(START_TEST_CHANNEL_COUNT);
    behaviours[2].live = true;
    behaviours[2].retriesBeforeFirstPicture = 5;

    const start_run run = runUntilSets("collector_start_retries", behaviours);

    REQUIRE(run.reachedSets);
    REQUIRE(run.result.ok);
    REQUIRE(run.status.sync.rejectedTotal == 0);
}

TEST_CASE("CapturePipeline fails the run when a source gives no first picture") {
    std::vector<start_behaviour> behaviours(START_TEST_CHANNEL_COUNT);
    behaviours[1].firstReadFails = true;

    StartTempDirectory directory("collector_start_no_picture");
    std::vector<std::unique_ptr<IVideoSource>> sources;
    for (const start_behaviour& behaviour : behaviours) {
        sources.push_back(std::make_unique<StartFakeSource>(std::make_shared<start_counters>(), behaviour));
    }
    CapturePipeline pipeline(makeStartConfig(directory.get_path()), std::move(sources), makeStartEncoder);
    REQUIRE(pipeline.start());
    // the other channels wait for a start that never comes: the run must end by itself, not hang
    const pipeline_result result = pipeline.wait();

    REQUIRE_FALSE(result.ok);
    REQUIRE(result.error.find("first picture") != std::string::npos);
    REQUIRE(pipeline.get_status().encodedSetTotal == 0);
}

TEST_CASE("CapturePipeline ends on a stop request while it still waits for a channel to open") {
    // channel 0 is live and is being read; channel 1 takes 2 s to open
    std::vector<start_behaviour> behaviours(START_TEST_CHANNEL_COUNT);
    behaviours[0].live = true;
    behaviours[0].readDelay = std::chrono::milliseconds(5);
    behaviours[1].openDelay = std::chrono::milliseconds(2000);

    StartTempDirectory directory("collector_start_stop");
    std::vector<std::unique_ptr<IVideoSource>> sources;
    for (const start_behaviour& behaviour : behaviours) {
        sources.push_back(std::make_unique<StartFakeSource>(std::make_shared<start_counters>(), behaviour));
    }
    CapturePipeline pipeline(makeStartConfig(directory.get_path()), std::move(sources), makeStartEncoder);
    REQUIRE(pipeline.start());
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    const std::chrono::steady_clock::time_point stopTime = std::chrono::steady_clock::now();
    pipeline.requestStop();
    const pipeline_result result = pipeline.wait();
    const std::chrono::steady_clock::duration took = std::chrono::steady_clock::now() - stopTime;

    REQUIRE(result.ok);
    REQUIRE(pipeline.get_status().encodedSetTotal == 0);
    // bounded by the open that was under way, not by anything that waits for the start
    REQUIRE(took < std::chrono::seconds(5));
}
