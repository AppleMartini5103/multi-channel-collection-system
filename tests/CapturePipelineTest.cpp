#include <cstddef>
#include <cstdint>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "encoder/X264Encoder.h"
#include "pipeline/CapturePipeline.h"
#include "pipeline/StageQueueFactory.h"
#include "source/FfmpegReader.h"
#include "storage/DiskGuard.h"
#include "storage/ISegmentFile.h"
#include "storage/NativeSegmentFile.h"

namespace {

constexpr int TEST_WIDTH = 320;
constexpr int TEST_HEIGHT = 240;
constexpr int TEST_FPS = 30;
constexpr size_t TEST_CHANNEL_COUNT = 3;
constexpr uint64_t ENDLESS = 0;
// a test that waits for the pipeline gives up after this long instead of hanging
constexpr std::chrono::seconds TEST_WAIT_LIMIT(20);

enum class fake_failure {
    none,
    open_fails,
    read_throws
};

// produces pictures without any device or file. counts are atomic: the test reads them from its own thread
class FakeVideoSource final : public IVideoSource {
public:
    FakeVideoSource(uint64_t pictureCount, fake_failure failure)
        : _pictureCount(pictureCount)
        , _failure(failure)
        , _opened(false) {
    }

    const char* get_name() const override {
        return "fake_video";
    }

    bool open() override {
        if (openDelay.count() > 0) {
            std::this_thread::sleep_for(openDelay);
        }
        if (_failure == fake_failure::open_fails) {
            return false;
        }
        _opened = true;
        return true;
    }

    std::optional<video_source_info> get_info() const override {
        if (!_opened) {
            return std::nullopt;
        }
        video_source_info info;
        info.width = TEST_WIDTH;
        info.height = TEST_HEIGHT;
        info.nominalFps = TEST_FPS;
        return info;
    }

    video_read_result read() override {
        if (_failure == fake_failure::read_throws) {
            throw std::runtime_error("fake read failure");
        }
        if (readDelay.count() > 0) {
            std::this_thread::sleep_for(readDelay);
        }
        video_read_result result;
        const uint64_t index = readTotal.fetch_add(1);
        if (_pictureCount != ENDLESS && index >= _pictureCount) {
            result.status = video_read_status::end_of_stream;
            return result;
        }
        const size_t lumaSize = static_cast<size_t>(TEST_WIDTH) * TEST_HEIGHT;
        std::shared_ptr<std::vector<uint8_t>> pixels =
            std::make_shared<std::vector<uint8_t>>(lumaSize * 3 / 2, uint8_t{128});
        for (size_t offset = 0; offset < lumaSize; ++offset) {
            (*pixels)[offset] = static_cast<uint8_t>((offset + index * 4) & 0xFF);
        }
        result.status = video_read_status::ok;
        result.picture.width = TEST_WIDTH;
        result.picture.height = TEST_HEIGHT;
        result.picture.pixels = std::move(pixels);
        if (arrivalAge.has_value()) {
            result.arrival = capture_clock_t::now() - *arrivalAge;
        }
        return result;
    }

    void close() override {
        _opened = false;
        closeTotal.fetch_add(1);
        if (closeNote != nullptr) {
            closeNote->fetch_add(1);
        }
    }

    std::atomic<uint64_t> readTotal{0};
    std::atomic<int> closeTotal{0};
    // set before the pipeline starts: counts the closes for a test that outlives the source
    std::shared_ptr<std::atomic<int>> closeNote;
    // set before the source is handed over: opening takes this long, as a camera does
    std::chrono::milliseconds openDelay{0};
    // set before the pipeline starts: the pictures say they arrived this long before the read returned
    std::optional<std::chrono::nanoseconds> arrivalAge;
    // set before the pipeline starts: every read takes this long, so the channel misses ticks
    std::chrono::milliseconds readDelay{0};

private:
    uint64_t _pictureCount;
    fake_failure _failure;
    bool _opened;
};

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

pipeline_config makeConfig(const std::filesystem::path& outputRoot,
                           stage_queue_backend backend = stage_queue_backend::mutex) {
    pipeline_config config;
    config.queueBackend = backend;
    config.collectorId = "test";
    config.fps = TEST_FPS;
    config.encoderPreset = "ultrafast";
    config.encoderZeroLatency = true;
    config.encoderThreads = 1;
    config.frameQueueCapacity = TEST_CHANNEL_COUNT * 8;
    config.packetQueueCapacity = 64;
    config.outputRoot = outputRoot;
    config.segmentSeconds = 1;
    config.cutMode = segment_cut_mode::force_keyframe;
    config.drainLimit = std::chrono::seconds(10);
    return config;
}

std::vector<std::unique_ptr<IVideoSource>> makeSources(size_t count, uint64_t pictureCount,
                                                       fake_failure lastFailure = fake_failure::none) {
    std::vector<std::unique_ptr<IVideoSource>> sources;
    for (size_t channel = 0; channel < count; ++channel) {
        const fake_failure failure = channel + 1 == count ? lastFailure : fake_failure::none;
        sources.push_back(std::make_unique<FakeVideoSource>(pictureCount, failure));
    }
    return sources;
}

std::unique_ptr<IEncoder> makeEncoder() {
    return std::make_unique<X264Encoder>();
}

uint64_t countDecodedPictures(const std::filesystem::path& path) {
    ffmpeg_reader_config config;
    config.url = path.string();
    FfmpegReader reader(config);
    if (!reader.open()) {
        return 0;
    }
    uint64_t count = 0;
    while (reader.read().status == video_read_status::ok) {
        count += 1;
    }
    return count;
}

struct index_row {
    size_t channel = 0;
    std::string fileName;
    uint64_t packetCount = 0;
    bool startsWithKeyframe = false;
};

// columns: segment,channel,file,first_tick,last_tick,packets,bytes,cut_mode,starts_with_keyframe
std::vector<index_row> readIndex(const std::filesystem::path& path) {
    std::vector<index_row> rows;
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);  // header
    while (std::getline(file, line)) {
        std::vector<std::string> fields;
        size_t start = 0;
        for (;;) {
            const size_t comma = line.find(',', start);
            fields.push_back(line.substr(start, comma == std::string::npos ? comma : comma - start));
            if (comma == std::string::npos) {
                break;
            }
            start = comma + 1;
        }
        if (fields.size() != 9) {
            continue;
        }
        index_row row;
        row.channel = static_cast<size_t>(std::stoull(fields[1]));
        row.fileName = fields[2];
        row.packetCount = std::stoull(fields[5]);
        row.startsWithKeyframe = fields[8] == "1";
        rows.push_back(row);
    }
    return rows;
}

}  // namespace

TEST_CASE("CapturePipeline refuses a channel count or a rate outside the allowed range") {
    TempDirectory directory("collector_pipeline_refuse");
    {
        CapturePipeline pipeline(makeConfig(directory.get_path()), makeSources(2, ENDLESS), makeEncoder);
        REQUIRE_FALSE(pipeline.start());
    }
    {
        pipeline_config config = makeConfig(directory.get_path());
        config.fps = 10;
        CapturePipeline pipeline(config, makeSources(TEST_CHANNEL_COUNT, ENDLESS), makeEncoder);
        REQUIRE_FALSE(pipeline.start());
    }
    {
        pipeline_config config = makeConfig(directory.get_path());
        config.frameQueueCapacity = 0;
        CapturePipeline pipeline(config, makeSources(TEST_CHANNEL_COUNT, ENDLESS), makeEncoder);
        REQUIRE_FALSE(pipeline.start());
    }
}

TEST_CASE("CapturePipeline stores every verified set as a decodable segment file per channel") {
    constexpr uint64_t PICTURE_COUNT = 75;  // 2.5 seconds: the run crosses two segment boundaries
    const stage_queue_backend backend = GENERATE(stage_queue_backend::mutex, stage_queue_backend::lock_free);
    CAPTURE(toText(backend));
    TempDirectory directory("collector_pipeline_store");
    CapturePipeline pipeline(makeConfig(directory.get_path(), backend), makeSources(TEST_CHANNEL_COUNT, PICTURE_COUNT),
                             makeEncoder);
    REQUIRE(pipeline.start());
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();
    REQUIRE(status.queueBackend == backend);

    INFO("verified=" << status.sync.verifiedTotal << " locked=" << status.sync.lockedTotal << " rejected="
                     << status.sync.rejectedTotal << " worst_offset_us=" << status.sync.worstOffset.count() / 1000);
    REQUIRE(result.ok);
    REQUIRE(status.sync.lockedTotal > 0);
    REQUIRE(status.sync.lockedTotal + status.sync.rejectedTotal == status.sync.verifiedTotal);
    REQUIRE(status.encodedSetTotal == status.sync.lockedTotal);
    // zero latency: one packet per picture, and nothing was dropped on the way to the files
    REQUIRE(status.packetQueue.droppedTotal == 0);
    REQUIRE(status.storedPacketTotal == status.encodedSetTotal * TEST_CHANNEL_COUNT);
    REQUIRE(status.writeFailureTotal == 0);
    REQUIRE(status.discardedAtStopTotal == 0);
    // the period worst offset is handed out once, then starts over
    REQUIRE(pipeline.takePeriodWorstOffset() == status.sync.worstOffset);
    REQUIRE(pipeline.takePeriodWorstOffset() == std::chrono::nanoseconds(0));

    REQUIRE(std::filesystem::exists(status.sessionDirectory / "index.csv"));
    const std::vector<index_row> rows = readIndex(status.sessionDirectory / "index.csv");
    REQUIRE(rows.size() >= TEST_CHANNEL_COUNT * 2);

    uint64_t indexedPackets = 0;
    for (const index_row& row : rows) {
        REQUIRE(row.channel < TEST_CHANNEL_COUNT);
        REQUIRE(row.startsWithKeyframe);
        REQUIRE(countDecodedPictures(status.sessionDirectory / row.fileName) == row.packetCount);
        indexedPackets += row.packetCount;
    }
    REQUIRE(indexedPackets == status.storedPacketTotal);

    // the status names the closed files, the latest ones when there are more than it may carry
    REQUIRE(status.closedFiles.size() == std::min(rows.size(), MAX_REPORTED_FILES));
    const std::string sessionFolder = status.sessionDirectory.filename().string();
    REQUIRE(status.closedFiles.back() == sessionFolder + "/" + rows.back().fileName);
}

TEST_CASE("CapturePipeline reports how old the picture of each channel was at its tick") {
    constexpr std::chrono::milliseconds STAMPED_AGE(40);
    // a picture waits for its tick at most one period, plus what the machine adds. far below this
    constexpr std::chrono::seconds AGE_CEILING(5);
    TempDirectory directory("collector_pipeline_picture_age");
    std::vector<std::unique_ptr<IVideoSource>> sources;
    for (size_t channel = 0; channel < TEST_CHANNEL_COUNT; ++channel) {
        std::unique_ptr<FakeVideoSource> source = std::make_unique<FakeVideoSource>(30, fake_failure::none);
        if (channel == 0) {
            source->arrivalAge = STAMPED_AGE;
        } else if (channel == 1) {
            // a stamp from the future: the age is taken as zero
            source->arrivalAge = -std::chrono::hours(1);
        }
        sources.push_back(std::move(source));
    }
    CapturePipeline pipeline(makeConfig(directory.get_path()), std::move(sources), makeEncoder);
    REQUIRE(pipeline.start());
    REQUIRE(pipeline.wait().ok);

    const pipeline_status status = pipeline.get_status();
    REQUIRE(status.channels.size() == TEST_CHANNEL_COUNT);
    // the age is the stamp of the frame minus the arrival: at least what the source said
    REQUIRE(status.channels[0].stampedPictureTotal == status.channels[0].capturedTotal);
    REQUIRE(status.channels[0].lastPictureAge >= STAMPED_AGE);
    REQUIRE(status.channels[0].worstPictureAge >= status.channels[0].lastPictureAge);
    REQUIRE(status.channels[0].worstPictureAge < AGE_CEILING);
    REQUIRE(status.channels[1].stampedPictureTotal == status.channels[1].capturedTotal);
    REQUIRE(status.channels[1].lastPictureAge == std::chrono::nanoseconds(0));
    REQUIRE(status.channels[1].worstPictureAge == std::chrono::nanoseconds(0));
    // a source that does not stamp: nothing is counted and no age is made up
    REQUIRE(status.channels[2].capturedTotal > 0);
    REQUIRE(status.channels[2].stampedPictureTotal == 0);
    REQUIRE(status.channels[2].worstPictureAge == std::chrono::nanoseconds(0));
}

TEST_CASE("CapturePipeline stores its sets when the capture threads sleep until their tick") {
    TempDirectory directory("collector_pipeline_tick_wait_sleep");
    pipeline_config config = makeConfig(directory.get_path());
    config.tickWait = tick_wait_mode::sleep;
    CapturePipeline pipeline(config, makeSources(TEST_CHANNEL_COUNT, 30), makeEncoder);
    REQUIRE(pipeline.start());
    REQUIRE(pipeline.wait().ok);

    const pipeline_status status = pipeline.get_status();
    REQUIRE(status.encodedSetTotal > 0);
    REQUIRE(status.storedPacketTotal == status.encodedSetTotal * TEST_CHANNEL_COUNT);
    for (const channel_status& channel : status.channels) {
        REQUIRE(channel.capturedTotal > 0);
    }
}

TEST_CASE("CapturePipeline in store mode keeps the pictures of the sets a slow channel misses, and lists them") {
    // the last channel takes longer than a period for every picture: about every other set lacks it
    constexpr std::chrono::milliseconds SLOW_READ(50);
    constexpr uint64_t SLOW_PICTURES = 20;
    TempDirectory directory("collector_pipeline_rejected_store");
    pipeline_config config = makeConfig(directory.get_path());
    config.rejectedSet = rejected_set_policy::store;
    config.releaseWaitLimit = std::chrono::milliseconds(0);
    std::vector<std::unique_ptr<IVideoSource>> sources;
    for (size_t channel = 0; channel < TEST_CHANNEL_COUNT; ++channel) {
        const bool slow = channel + 1 == TEST_CHANNEL_COUNT;
        std::unique_ptr<FakeVideoSource> source =
            std::make_unique<FakeVideoSource>(slow ? SLOW_PICTURES : ENDLESS, fake_failure::none);
        if (slow) {
            source->readDelay = SLOW_READ;
        }
        sources.push_back(std::move(source));
    }
    CapturePipeline pipeline(config, std::move(sources), makeEncoder);
    REQUIRE(pipeline.start());
    REQUIRE(pipeline.wait().ok);

    const pipeline_status status = pipeline.get_status();
    INFO("rejected=" << status.sync.rejectedTotal << " unlocked_stored=" << status.unlockedStoredTotal
                     << " encoded=" << status.encodedSetTotal << " stored_packets=" << status.storedPacketTotal);
    REQUIRE(status.sync.rejectedTotal > 0);
    REQUIRE(status.unlockedStoredTotal > 0);
    REQUIRE(status.unlockedStoredTotal <= status.sync.rejectedTotal);
    // more was stored than the locked sets alone hold
    REQUIRE(status.storedPacketTotal > status.encodedSetTotal * TEST_CHANNEL_COUNT);

    uint64_t rows = 0;
    std::ifstream list(status.sessionDirectory / "unlocked.csv");
    REQUIRE(list.is_open());
    std::string line;
    REQUIRE(std::getline(list, line));
    REQUIRE(line == "tick,verdict,max_offset_us,stored_channels");
    while (std::getline(list, line)) {
        rows += 1;
    }
    REQUIRE(rows == status.unlockedStoredTotal);
}

TEST_CASE("CapturePipeline reports the failure of a source that cannot be opened") {
    TempDirectory directory("collector_pipeline_open_failure");
    CapturePipeline pipeline(makeConfig(directory.get_path()),
                             makeSources(TEST_CHANNEL_COUNT, ENDLESS, fake_failure::open_fails), makeEncoder);
    REQUIRE(pipeline.start());
    const pipeline_result result = pipeline.wait();

    REQUIRE_FALSE(result.ok);
    REQUIRE(result.error.find("open failed") != std::string::npos);
    REQUIRE(pipeline.get_status().encodedSetTotal == 0);
}

TEST_CASE("CapturePipeline carries an exception of a capture thread to the caller of wait") {
    TempDirectory directory("collector_pipeline_exception");
    CapturePipeline pipeline(makeConfig(directory.get_path()),
                             makeSources(TEST_CHANNEL_COUNT, ENDLESS, fake_failure::read_throws), makeEncoder);
    REQUIRE(pipeline.start());
    const pipeline_result result = pipeline.wait();

    REQUIRE_FALSE(result.ok);
    REQUIRE(result.error == "fake read failure");
}

TEST_CASE("CapturePipeline ends on a stop request and saves what was queued") {
    const stage_queue_backend backend = GENERATE(stage_queue_backend::mutex, stage_queue_backend::lock_free);
    CAPTURE(toText(backend));
    TempDirectory directory("collector_pipeline_stop");
    CapturePipeline pipeline(makeConfig(directory.get_path(), backend), makeSources(TEST_CHANNEL_COUNT, ENDLESS),
                             makeEncoder);
    REQUIRE(pipeline.start());

    // wait for real progress instead of a fixed time
    const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + TEST_WAIT_LIMIT;
    while (pipeline.get_status().encodedSetTotal < 10 && std::chrono::steady_clock::now() < limit) {
        std::this_thread::yield();
    }
    REQUIRE(pipeline.get_status().encodedSetTotal >= 10);

    pipeline.requestStop();
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();

    REQUIRE(result.ok);
    REQUIRE(status.discardedAtStopTotal == 0);
    REQUIRE(status.storedPacketTotal == status.encodedSetTotal * TEST_CHANNEL_COUNT);
    REQUIRE(status.frameQueue.size == 0);
    REQUIRE(status.packetQueue.size == 0);
}

namespace {

// an encoder that takes a fixed time per picture, so that pictures pile up in front of it
class SlowEncoder final : public IEncoder {
public:
    explicit SlowEncoder(std::chrono::milliseconds delay)
        : _delay(delay) {
    }

    const char* get_name() const override {
        return "slow_encoder";
    }

    bool open(const encoder_config& config) override {
        return _inner.open(config);
    }

    bool encode(const decoded_picture& picture, uint64_t tick, bool forceKeyframe,
                std::vector<encoded_packet>& output) override {
        std::this_thread::sleep_for(_delay);
        return _inner.encode(picture, tick, forceKeyframe, output);
    }

    bool flush(std::vector<encoded_packet>& output) override {
        return _inner.flush(output);
    }

    void close() override {
        _inner.close();
    }

private:
    std::chrono::milliseconds _delay;
    X264Encoder _inner;
};

// the channels of a set are encoded at the same time (design 4.19): a set costs one encode time,
// and that is longer than the 33 ms between two sets
constexpr std::chrono::milliseconds SLOW_ENCODE_TIME(90);
constexpr size_t BACKLOG_FRAMES = 60;

std::unique_ptr<IEncoder> makeSlowEncoder() {
    return std::make_unique<SlowEncoder>(SLOW_ENCODE_TIME);
}

// a pipeline whose encode stage falls behind, stopped once enough frames are waiting
pipeline_config makeBacklogConfig(const std::filesystem::path& outputRoot, std::chrono::milliseconds drainLimit,
                                  stage_queue_backend backend) {
    pipeline_config config = makeConfig(outputRoot, backend);
    config.frameQueueCapacity = TEST_CHANNEL_COUNT * 200;
    config.drainLimit = drainLimit;
    return config;
}

bool waitForBacklog(const CapturePipeline& pipeline) {
    const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + TEST_WAIT_LIMIT;
    while (pipeline.get_status().frameQueue.size < BACKLOG_FRAMES) {
        if (std::chrono::steady_clock::now() >= limit) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

}  // namespace

TEST_CASE("CapturePipeline saves a long backlog at a stop when there is no drain limit") {
    const stage_queue_backend backend = GENERATE(stage_queue_backend::mutex, stage_queue_backend::lock_free);
    CAPTURE(toText(backend));
    TempDirectory directory("collector_pipeline_drain_all");
    CapturePipeline pipeline(makeBacklogConfig(directory.get_path(), std::chrono::milliseconds(0), backend),
                             makeSources(TEST_CHANNEL_COUNT, ENDLESS), makeSlowEncoder);
    REQUIRE(pipeline.start());
    REQUIRE(waitForBacklog(pipeline));

    const std::chrono::steady_clock::time_point stopped = std::chrono::steady_clock::now();
    pipeline.requestStop();
    const pipeline_result result = pipeline.wait();
    const std::chrono::milliseconds drainTime =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stopped);
    const pipeline_status status = pipeline.get_status();

    INFO("drain_ms=" << drainTime.count() << " encoded_sets=" << status.encodedSetTotal);
    REQUIRE(result.ok);
    // the backlog took time to save, and nothing of it was given up
    REQUIRE(drainTime >= SLOW_ENCODE_TIME * static_cast<int>(BACKLOG_FRAMES / TEST_CHANNEL_COUNT / 2));
    REQUIRE(status.discardedAtStopTotal == 0);
    REQUIRE(status.frameQueue.droppedTotal == 0);
    REQUIRE(status.storedPacketTotal == status.encodedSetTotal * TEST_CHANNEL_COUNT);
    REQUIRE(status.frameQueue.size == 0);
    REQUIRE(status.packetQueue.size == 0);
}

TEST_CASE("CapturePipeline gives up what is left when the drain limit runs out, and counts it") {
    constexpr std::chrono::milliseconds DRAIN_LIMIT(300);
    const stage_queue_backend backend = GENERATE(stage_queue_backend::mutex, stage_queue_backend::lock_free);
    CAPTURE(toText(backend));
    TempDirectory directory("collector_pipeline_drain_limit");
    CapturePipeline pipeline(makeBacklogConfig(directory.get_path(), DRAIN_LIMIT, backend),
                             makeSources(TEST_CHANNEL_COUNT, ENDLESS), makeSlowEncoder);
    REQUIRE(pipeline.start());
    REQUIRE(waitForBacklog(pipeline));

    const std::chrono::steady_clock::time_point stopped = std::chrono::steady_clock::now();
    pipeline.requestStop();
    const pipeline_result result = pipeline.wait();
    const std::chrono::milliseconds drainTime =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - stopped);
    const pipeline_status status = pipeline.get_status();

    INFO("drain_ms=" << drainTime.count() << " discarded=" << status.discardedAtStopTotal);
    // giving up is not a failure of the run: the files written so far are complete
    REQUIRE(result.ok);
    REQUIRE(status.discardedAtStopTotal > 0);
    // the stop did not take much longer than the limit: one picture in progress is finished
    REQUIRE(drainTime < DRAIN_LIMIT + std::chrono::seconds(2));
    REQUIRE(status.frameQueue.size == 0);
    REQUIRE(status.packetQueue.size == 0);
    // the store stage gives up its queue too: never more is stored than was encoded
    REQUIRE(status.storedPacketTotal <= status.encodedSetTotal * TEST_CHANNEL_COUNT);
    REQUIRE(status.storedPacketTotal > 0);
}

namespace {

constexpr size_t FLUSH_BURST = 50;
constexpr size_t SMALL_PACKET_QUEUE = 8;

// an encoder that holds packets back and gives them all at the flush, as an encoder with
// look-ahead does: the burst is larger than the packet queue
class BurstFlushEncoder final : public IEncoder {
public:
    const char* get_name() const override {
        return "burst_flush_encoder";
    }

    bool open(const encoder_config& config) override {
        return _inner.open(config);
    }

    bool encode(const decoded_picture& picture, uint64_t tick, bool forceKeyframe,
                std::vector<encoded_packet>& output) override {
        const size_t before = output.size();
        if (!_inner.encode(picture, tick, forceKeyframe, output)) {
            return false;
        }
        if (output.size() > before) {
            _last = output.back();
        }
        return true;
    }

    bool flush(std::vector<encoded_packet>& output) override {
        if (!_inner.flush(output)) {
            return false;
        }
        for (size_t index = 0; index < FLUSH_BURST; ++index) {
            encoded_packet packet = _last;
            packet.keyframe = false;
            output.push_back(std::move(packet));
        }
        return true;
    }

    void close() override {
        _inner.close();
    }

private:
    X264Encoder _inner;
    encoded_packet _last;
};

std::unique_ptr<IEncoder> makeBurstFlushEncoder() {
    return std::make_unique<BurstFlushEncoder>();
}

}  // namespace

TEST_CASE("CapturePipeline saves every packet an encoder gives at the end, also more than the queue holds") {
    const stage_queue_backend backend = GENERATE(stage_queue_backend::mutex, stage_queue_backend::lock_free);
    CAPTURE(toText(backend));
    TempDirectory directory("collector_pipeline_flush_burst");
    pipeline_config config = makeConfig(directory.get_path(), backend);
    config.packetQueueCapacity = SMALL_PACKET_QUEUE;
    CapturePipeline pipeline(config, makeSources(TEST_CHANNEL_COUNT, ENDLESS), makeBurstFlushEncoder);
    REQUIRE(pipeline.start());

    const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + TEST_WAIT_LIMIT;
    while (pipeline.get_status().encodedSetTotal < 10 && std::chrono::steady_clock::now() < limit) {
        std::this_thread::yield();
    }
    REQUIRE(pipeline.get_status().encodedSetTotal >= 10);

    pipeline.requestStop();
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();

    REQUIRE(result.ok);
    REQUIRE(status.packetQueue.droppedTotal == 0);
    REQUIRE(status.storedPacketTotal == (status.encodedSetTotal + FLUSH_BURST) * TEST_CHANNEL_COUNT);
    REQUIRE(status.packetQueue.size == 0);
}

namespace {

// a real file whose writes fail for a while, the way a disk does that is full and then has room again
class FlakyFile final : public ISegmentFile {
public:
    FlakyFile(int failFrom, int failUntil)
        : _failFrom(failFrom)
        , _failUntil(failUntil)
        , _writeCalls(0) {
    }

    bool open(const std::filesystem::path& path) override {
        return _inner.open(path);
    }

    bool write(const std::vector<uint8_t>& bytes) override {
        _writeCalls += 1;
        if (_writeCalls >= _failFrom && _writeCalls <= _failUntil) {
            return false;
        }
        return _inner.write(bytes);
    }

    bool truncate(uint64_t length) override {
        return _inner.truncate(length);
    }

    bool sync() override {
        return _inner.sync();
    }

    void close() override {
        _inner.close();
    }

private:
    int _failFrom;
    int _failUntil;
    int _writeCalls;
    NativeSegmentFile _inner;
};

constexpr size_t FLAKY_CHANNEL = 1;
constexpr int NEVER_FAILS = -1;
constexpr int LAST_WRITE_OF_ANY_RUN = 1000000;

// the store stage makes one file object per channel, in channel order: the second one is flaky
segment_file_factory_t makeFlakyFactory(int failFrom, int failUntil) {
    const std::shared_ptr<size_t> made = std::make_shared<size_t>(0);
    return [made, failFrom, failUntil]() -> std::unique_ptr<ISegmentFile> {
        const size_t channel = (*made)++;
        if (channel == FLAKY_CHANNEL) {
            return std::make_unique<FlakyFile>(failFrom, failUntil);
        }
        return std::make_unique<FlakyFile>(NEVER_FAILS, NEVER_FAILS);
    };
}

}  // namespace

TEST_CASE("CapturePipeline keeps the other channels stored while one cannot write, and brings it back") {
    constexpr uint64_t PICTURE_COUNT = 150;  // 5 seconds
    constexpr int FIRST_FAILED_WRITE = 10;
    // the write after the first failure is the keyframe the store stage asked for: it fails too,
    // and the next one, asked for a second later, is stored
    constexpr int LAST_FAILED_WRITE = 11;
    TempDirectory directory("collector_pipeline_write_failure");
    pipeline_config config = makeConfig(directory.get_path());
    // one segment for the whole run and the encoder's own keyframe distance (250 pictures): the
    // only keyframe that can bring the channel back is the one the store stage asks for
    config.segmentSeconds = 60;
    config.segmentFileFactory = makeFlakyFactory(FIRST_FAILED_WRITE, LAST_FAILED_WRITE);
    CapturePipeline pipeline(config, makeSources(TEST_CHANNEL_COUNT, PICTURE_COUNT), makeEncoder);
    REQUIRE(pipeline.start());
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();

    REQUIRE(result.ok);
    REQUIRE(status.encodedSetTotal > 100);
    REQUIRE(status.packetQueue.droppedTotal == 0);
    REQUIRE(status.channels.size() == TEST_CHANNEL_COUNT);

    uint64_t failures = 0;
    for (const channel_status& channel : status.channels) {
        CAPTURE(channel.id, channel.writeFailureTotal);
        REQUIRE(channel.storing);
        if (channel.id != FLAKY_CHANNEL) {
            REQUIRE(channel.writeFailureTotal == 0);
        }
        failures += channel.writeFailureTotal;
    }
    // the channel lost the two failed writes and what came before each keyframe, about a second
    // of pictures, not the rest of the run
    REQUIRE(status.channels[FLAKY_CHANNEL].writeFailureTotal >= 2);
    REQUIRE(status.channels[FLAKY_CHANNEL].writeFailureTotal < 2 * TEST_FPS);
    REQUIRE(status.writeFailureTotal == failures);
    REQUIRE(status.storedPacketTotal + failures == status.encodedSetTotal * TEST_CHANNEL_COUNT);

    const std::vector<index_row> rows = readIndex(status.sessionDirectory / "index.csv");
    std::vector<uint64_t> filesOf(TEST_CHANNEL_COUNT, 0);
    uint64_t indexedPackets = 0;
    for (const index_row& row : rows) {
        REQUIRE(row.channel < TEST_CHANNEL_COUNT);
        filesOf[row.channel] += 1;
        // every file, also the one cut short and the one started after the failure, decodes on its own
        REQUIRE(row.startsWithKeyframe);
        REQUIRE(countDecodedPictures(status.sessionDirectory / row.fileName) == row.packetCount);
        indexedPackets += row.packetCount;
    }
    REQUIRE(indexedPackets == status.storedPacketTotal);
    REQUIRE(filesOf[FLAKY_CHANNEL] == 2);
    REQUIRE(filesOf[0] == 1);
    REQUIRE(filesOf[2] == 1);
}

TEST_CASE("CapturePipeline goes on capturing and encoding when no channel can write") {
    constexpr uint64_t PICTURE_COUNT = 60;
    TempDirectory directory("collector_pipeline_write_failure_all");
    pipeline_config config = makeConfig(directory.get_path());
    config.segmentFileFactory = []() -> std::unique_ptr<ISegmentFile> {
        return std::make_unique<FlakyFile>(1, LAST_WRITE_OF_ANY_RUN);
    };
    CapturePipeline pipeline(config, makeSources(TEST_CHANNEL_COUNT, PICTURE_COUNT), makeEncoder);
    REQUIRE(pipeline.start());
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();

    // user decision 2026-12-27: the collection goes on even when every channel fails to store
    REQUIRE(result.ok);
    REQUIRE(status.encodedSetTotal > 0);
    REQUIRE(status.storedPacketTotal == 0);
    REQUIRE(status.writeFailureTotal == status.encodedSetTotal * TEST_CHANNEL_COUNT);
    for (const channel_status& channel : status.channels) {
        REQUIRE_FALSE(channel.storing);
        REQUIRE(channel.writeFailureTotal == status.encodedSetTotal);
    }
    REQUIRE(readIndex(status.sessionDirectory / "index.csv").empty());
}

namespace {

constexpr size_t FOUR_CHANNELS = 4;
// sets the run stores before its channels are changed, and sets watched after the change
constexpr uint64_t SETS_BEFORE_CHANGE = 15;
constexpr uint64_t SETS_AFTER_CHANGE = 40;
// sets a loaded test machine may lose to its own lateness in such a run. a change that costs the
// other channels their sets loses every set after it, far more than this
constexpr uint64_t TOLERATED_REJECTIONS = 3;

// room for four channels, whatever the run starts with
pipeline_config makeRoomyConfig(const std::filesystem::path& outputRoot,
                                tick_wait_mode tickWait = tick_wait_mode::spin) {
    pipeline_config config = makeConfig(outputRoot);
    config.frameQueueCapacity = FOUR_CHANNELS * 8;
    config.channelCapacity = FOUR_CHANNELS;
    config.tickWait = tickWait;
    return config;
}

// the sources and, for the test, a look at each of them. the pipeline owns them
struct fake_sources {
    std::vector<std::unique_ptr<IVideoSource>> owned;
    std::vector<FakeVideoSource*> fakes;
};

fake_sources makeWatchedSources(size_t count) {
    fake_sources sources;
    for (size_t channel = 0; channel < count; ++channel) {
        std::unique_ptr<FakeVideoSource> fake = std::make_unique<FakeVideoSource>(ENDLESS, fake_failure::none);
        sources.fakes.push_back(fake.get());
        sources.owned.push_back(std::move(fake));
    }
    return sources;
}

template <typename Condition>
bool waitUntil(Condition condition) {
    const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + TEST_WAIT_LIMIT;
    while (!condition()) {
        if (std::chrono::steady_clock::now() >= limit) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

bool waitForLockedSets(const CapturePipeline& pipeline, uint64_t wanted) {
    return waitUntil([&pipeline, wanted]() {
        return pipeline.get_status().sync.lockedTotal >= wanted;
    });
}

uint64_t countPacketsOf(const std::vector<index_row>& rows, size_t channel) {
    uint64_t total = 0;
    for (const index_row& row : rows) {
        total += row.channel == channel ? row.packetCount : 0;
    }
    return total;
}

size_t countSessionFolders(const std::filesystem::path& outputRoot) {
    size_t count = 0;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(outputRoot)) {
        count += entry.is_directory() ? 1 : 0;
    }
    return count;
}

}  // namespace

TEST_CASE("CapturePipeline takes the fourth channel out while it runs, and the other three lose no set") {
    TempDirectory directory("collector_pipeline_leave");
    fake_sources sources = makeWatchedSources(FOUR_CHANNELS);
    CapturePipeline pipeline(makeRoomyConfig(directory.get_path()), std::move(sources.owned), makeEncoder);
    REQUIRE(pipeline.start());
    REQUIRE(waitForLockedSets(pipeline, SETS_BEFORE_CHANGE));
    REQUIRE(pipeline.get_channel_count() == FOUR_CHANNELS);
    REQUIRE(pipeline.get_status().channels.size() == FOUR_CHANNELS);

    REQUIRE(pipeline.removeChannel());
    // the status has three channels from the request on
    REQUIRE(pipeline.get_channel_count() == 3);
    REQUIRE(pipeline.get_status().channels.size() == 3);
    const uint64_t lockedAtChange = pipeline.get_status().sync.lockedTotal;
    // the capture thread of the channel ends by itself and closes its source, long before the run ends
    REQUIRE(waitUntil([&sources]() {
        return sources.fakes[3]->closeTotal.load() == 1;
    }));
    const uint64_t readAtClose = sources.fakes[3]->readTotal.load();
    // sets of three are whole sets now: the run goes on storing
    REQUIRE(waitForLockedSets(pipeline, lockedAtChange + SETS_AFTER_CHANGE));
    REQUIRE(sources.fakes[3]->readTotal.load() == readAtClose);
    for (size_t channel = 0; channel < 3; ++channel) {
        REQUIRE(sources.fakes[channel]->closeTotal.load() == 0);
    }

    pipeline.requestStop();
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();
    INFO("locked=" << status.sync.lockedTotal << " rejected=" << status.sync.rejectedTotal);
    REQUIRE(result.ok);
    REQUIRE(status.sync.rejectedTotal <= TOLERATED_REJECTIONS);
    REQUIRE(status.packetQueue.droppedTotal == 0);
    REQUIRE(status.writeFailureTotal == 0);
    // one run, one folder: nothing was stopped and started
    REQUIRE(countSessionFolders(directory.get_path()) == 1);

    const std::vector<index_row> rows = readIndex(status.sessionDirectory / "index.csv");
    const uint64_t packetsOfFirst = countPacketsOf(rows, 0);
    const uint64_t packetsOfFourth = countPacketsOf(rows, 3);
    // every locked set is one packet of each channel it had
    REQUIRE(packetsOfFirst == status.sync.lockedTotal);
    REQUIRE(countPacketsOf(rows, 1) == packetsOfFirst);
    REQUIRE(countPacketsOf(rows, 2) == packetsOfFirst);
    REQUIRE(packetsOfFourth >= SETS_BEFORE_CHANGE);
    REQUIRE(packetsOfFourth + SETS_AFTER_CHANGE <= packetsOfFirst);
    REQUIRE(status.storedPacketTotal == packetsOfFirst * 3 + packetsOfFourth);
    // the files of the channel that left were closed whole
    for (const index_row& row : rows) {
        if (row.channel == 3) {
            REQUIRE(countDecodedPictures(status.sessionDirectory / row.fileName) == row.packetCount);
        }
    }
}

TEST_CASE("CapturePipeline lets a fourth channel in while it runs, and the three go on while its source opens") {
    constexpr std::chrono::milliseconds OPEN_TIME(400);
    TempDirectory directory("collector_pipeline_join");
    fake_sources sources = makeWatchedSources(3);
    CapturePipeline pipeline(makeRoomyConfig(directory.get_path()), std::move(sources.owned), makeEncoder);
    REQUIRE(pipeline.start());
    REQUIRE(waitForLockedSets(pipeline, SETS_BEFORE_CHANGE));

    std::unique_ptr<FakeVideoSource> added = std::make_unique<FakeVideoSource>(ENDLESS, fake_failure::none);
    FakeVideoSource* fourth = added.get();
    fourth->openDelay = OPEN_TIME;
    REQUIRE(pipeline.addChannel(std::move(added)));
    // the source is still opening: nothing has changed yet
    const uint64_t lockedAtRequest = pipeline.get_status().sync.lockedTotal;
    REQUIRE(pipeline.get_channel_count() == 3);
    REQUIRE(pipeline.get_status().channels.size() == 3);

    REQUIRE(waitUntil([&pipeline]() {
        return pipeline.get_channel_count() == FOUR_CHANNELS;
    }));
    // about twelve ticks passed while the source opened, and the three channels made their sets
    const uint64_t lockedAtJoin = pipeline.get_status().sync.lockedTotal;
    REQUIRE(lockedAtJoin >= lockedAtRequest + 6);
    REQUIRE(pipeline.get_status().channels.size() == FOUR_CHANNELS);
    REQUIRE_FALSE(pipeline.takeChannelChangeFailure());

    REQUIRE(waitForLockedSets(pipeline, lockedAtJoin + SETS_AFTER_CHANGE));
    REQUIRE(pipeline.get_status().channels[3].capturedTotal >= SETS_AFTER_CHANGE - TOLERATED_REJECTIONS);

    pipeline.requestStop();
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();
    INFO("locked=" << status.sync.lockedTotal << " rejected=" << status.sync.rejectedTotal);
    REQUIRE(result.ok);
    REQUIRE(status.sync.rejectedTotal <= TOLERATED_REJECTIONS);
    REQUIRE(status.packetQueue.droppedTotal == 0);
    REQUIRE(countSessionFolders(directory.get_path()) == 1);
    REQUIRE(fourth->closeTotal.load() == 1);

    const std::vector<index_row> rows = readIndex(status.sessionDirectory / "index.csv");
    const uint64_t packetsOfFirst = countPacketsOf(rows, 0);
    const uint64_t packetsOfFourth = countPacketsOf(rows, 3);
    REQUIRE(packetsOfFirst == status.sync.lockedTotal);
    REQUIRE(packetsOfFourth >= SETS_AFTER_CHANGE - TOLERATED_REJECTIONS);
    REQUIRE(packetsOfFourth + SETS_BEFORE_CHANGE <= packetsOfFirst);
    REQUIRE(status.storedPacketTotal == packetsOfFirst * 3 + packetsOfFourth);
    for (const index_row& row : rows) {
        if (row.channel == 3) {
            // the first picture of the new channel starts its file
            REQUIRE(row.startsWithKeyframe);
            REQUIRE(countDecodedPictures(status.sessionDirectory / row.fileName) == row.packetCount);
        }
    }
}

TEST_CASE("CapturePipeline goes on with three channels when the fourth cannot come, and says so") {
    const fake_failure failure = GENERATE(fake_failure::open_fails, fake_failure::read_throws);
    TempDirectory directory("collector_pipeline_join_failure");
    fake_sources sources = makeWatchedSources(3);
    CapturePipeline pipeline(makeRoomyConfig(directory.get_path()), std::move(sources.owned), makeEncoder);
    REQUIRE(pipeline.start());
    REQUIRE(waitForLockedSets(pipeline, SETS_BEFORE_CHANGE));

    REQUIRE(pipeline.addChannel(std::make_unique<FakeVideoSource>(ENDLESS, failure)));
    REQUIRE(waitUntil([&pipeline]() {
        return pipeline.takeChannelChangeFailure();
    }));
    // told once
    REQUIRE_FALSE(pipeline.takeChannelChangeFailure());
    REQUIRE(pipeline.get_channel_count() == 3);
    const uint64_t lockedAtFailure = pipeline.get_status().sync.lockedTotal;
    REQUIRE(waitForLockedSets(pipeline, lockedAtFailure + SETS_BEFORE_CHANGE));

    // the place is free again: a source that works comes in
    REQUIRE(pipeline.addChannel(std::make_unique<FakeVideoSource>(ENDLESS, fake_failure::none)));
    REQUIRE(waitUntil([&pipeline]() {
        return pipeline.get_channel_count() == FOUR_CHANNELS;
    }));
    REQUIRE(waitUntil([&pipeline]() {
        return pipeline.get_status().channels[3].capturedTotal >= SETS_BEFORE_CHANGE;
    }));

    pipeline.requestStop();
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();
    REQUIRE(result.ok);
    REQUIRE(status.sync.rejectedTotal <= TOLERATED_REJECTIONS);
    REQUIRE(countSessionFolders(directory.get_path()) == 1);
}

TEST_CASE("CapturePipeline takes a channel out and lets it in again in one run") {
    const tick_wait_mode tickWait = GENERATE(tick_wait_mode::spin, tick_wait_mode::sleep);
    TempDirectory directory("collector_pipeline_leave_and_join");
    fake_sources sources = makeWatchedSources(FOUR_CHANNELS);
    // the pipeline destroys the source of the channel that left when another takes its place
    const std::shared_ptr<std::atomic<int>> closesOfFirstFourth = std::make_shared<std::atomic<int>>(0);
    sources.fakes[3]->closeNote = closesOfFirstFourth;
    CapturePipeline pipeline(makeRoomyConfig(directory.get_path(), tickWait), std::move(sources.owned), makeEncoder);
    REQUIRE(pipeline.start());
    REQUIRE(waitForLockedSets(pipeline, SETS_BEFORE_CHANGE));

    REQUIRE(pipeline.removeChannel());
    // at once, while the thread of the channel that left may still be ending
    std::unique_ptr<FakeVideoSource> added = std::make_unique<FakeVideoSource>(ENDLESS, fake_failure::none);
    FakeVideoSource* again = added.get();
    REQUIRE(pipeline.addChannel(std::move(added)));
    REQUIRE(waitUntil([&pipeline]() {
        return pipeline.get_channel_count() == FOUR_CHANNELS;
    }));
    const uint64_t lockedAtJoin = pipeline.get_status().sync.lockedTotal;
    REQUIRE(waitForLockedSets(pipeline, lockedAtJoin + SETS_AFTER_CHANGE));
    // the source the run began with was closed when its channel left
    REQUIRE(closesOfFirstFourth->load() == 1);

    pipeline.requestStop();
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();
    INFO("locked=" << status.sync.lockedTotal << " rejected=" << status.sync.rejectedTotal);
    REQUIRE(result.ok);
    REQUIRE(status.sync.rejectedTotal <= TOLERATED_REJECTIONS);
    REQUIRE(status.packetQueue.droppedTotal == 0);
    REQUIRE(countSessionFolders(directory.get_path()) == 1);
    REQUIRE(again->closeTotal.load() == 1);

    const std::vector<index_row> rows = readIndex(status.sessionDirectory / "index.csv");
    const uint64_t packetsOfFirst = countPacketsOf(rows, 0);
    const uint64_t packetsOfFourth = countPacketsOf(rows, 3);
    REQUIRE(packetsOfFirst == status.sync.lockedTotal);
    REQUIRE(packetsOfFourth >= SETS_BEFORE_CHANGE + SETS_AFTER_CHANGE - TOLERATED_REJECTIONS);
    REQUIRE(packetsOfFourth < packetsOfFirst);
    // one file before it left, one after it came back, at the least
    size_t filesOfFourth = 0;
    for (const index_row& row : rows) {
        if (row.channel == 3) {
            filesOfFourth += 1;
            REQUIRE(row.startsWithKeyframe);
            REQUIRE(countDecodedPictures(status.sessionDirectory / row.fileName) == row.packetCount);
        }
    }
    REQUIRE(filesOfFourth >= 2);
}

TEST_CASE("CapturePipeline refuses a channel change it cannot make") {
    TempDirectory directory("collector_pipeline_change_refused");
    SECTION("before it was started") {
        CapturePipeline pipeline(makeRoomyConfig(directory.get_path()), makeSources(FOUR_CHANNELS, ENDLESS),
                                 makeEncoder);
        REQUIRE_FALSE(pipeline.removeChannel());
        REQUIRE_FALSE(pipeline.addChannel(std::make_unique<FakeVideoSource>(ENDLESS, fake_failure::none)));
    }
    SECTION("below three channels") {
        CapturePipeline pipeline(makeRoomyConfig(directory.get_path()), makeSources(3, ENDLESS), makeEncoder);
        REQUIRE(pipeline.start());
        REQUIRE(waitForLockedSets(pipeline, 5));
        REQUIRE_FALSE(pipeline.removeChannel());
        REQUIRE(pipeline.get_channel_count() == 3);
        pipeline.requestStop();
        REQUIRE(pipeline.wait().ok);
    }
    SECTION("above the channels it has room for, and without a source") {
        CapturePipeline pipeline(makeRoomyConfig(directory.get_path()), makeSources(FOUR_CHANNELS, ENDLESS),
                                 makeEncoder);
        REQUIRE(pipeline.start());
        REQUIRE(waitForLockedSets(pipeline, 5));
        REQUIRE_FALSE(pipeline.addChannel(std::make_unique<FakeVideoSource>(ENDLESS, fake_failure::none)));
        REQUIRE(pipeline.removeChannel());
        REQUIRE_FALSE(pipeline.addChannel(nullptr));
        REQUIRE(pipeline.get_channel_count() == 3);
        pipeline.requestStop();
        REQUIRE(pipeline.wait().ok);
    }
    SECTION("without room for a fourth channel") {
        // no capacity given: the run has room for the three it starts with
        CapturePipeline pipeline(makeConfig(directory.get_path()), makeSources(3, ENDLESS), makeEncoder);
        REQUIRE(pipeline.start());
        REQUIRE(waitForLockedSets(pipeline, 5));
        REQUIRE_FALSE(pipeline.addChannel(std::make_unique<FakeVideoSource>(ENDLESS, fake_failure::none)));
        pipeline.requestStop();
        REQUIRE(pipeline.wait().ok);
    }
    SECTION("while a channel is still coming") {
        CapturePipeline pipeline(makeRoomyConfig(directory.get_path()), makeSources(3, ENDLESS), makeEncoder);
        REQUIRE(pipeline.start());
        REQUIRE(waitForLockedSets(pipeline, 5));
        std::unique_ptr<FakeVideoSource> slow = std::make_unique<FakeVideoSource>(ENDLESS, fake_failure::none);
        slow->openDelay = std::chrono::milliseconds(600);
        REQUIRE(pipeline.addChannel(std::move(slow)));
        REQUIRE_FALSE(pipeline.addChannel(std::make_unique<FakeVideoSource>(ENDLESS, fake_failure::none)));
        REQUIRE_FALSE(pipeline.removeChannel());
        REQUIRE(waitUntil([&pipeline]() {
            return pipeline.get_channel_count() == FOUR_CHANNELS;
        }));
        // it has come: the next change is taken
        REQUIRE(pipeline.removeChannel());
        pipeline.requestStop();
        REQUIRE(pipeline.wait().ok);
    }
    SECTION("after a stop was requested") {
        CapturePipeline pipeline(makeRoomyConfig(directory.get_path()), makeSources(FOUR_CHANNELS, ENDLESS),
                                 makeEncoder);
        REQUIRE(pipeline.start());
        REQUIRE(waitForLockedSets(pipeline, 5));
        pipeline.requestStop();
        REQUIRE_FALSE(pipeline.removeChannel());
        REQUIRE(pipeline.wait().ok);
    }
}

TEST_CASE("CapturePipeline waits for the start of its ticks before it changes its channels") {
    TempDirectory directory("collector_pipeline_change_at_start");
    SECTION("a start that succeeds") {
        fake_sources sources = makeWatchedSources(FOUR_CHANNELS);
        for (FakeVideoSource* fake : sources.fakes) {
            fake->openDelay = std::chrono::milliseconds(300);
        }
        CapturePipeline pipeline(makeRoomyConfig(directory.get_path()), std::move(sources.owned), makeEncoder);
        REQUIRE(pipeline.start());
        // no source is open yet
        REQUIRE(pipeline.removeChannel());
        REQUIRE(pipeline.get_channel_count() == 3);
        REQUIRE(waitForLockedSets(pipeline, SETS_BEFORE_CHANGE));
        pipeline.requestStop();
        const pipeline_result result = pipeline.wait();
        REQUIRE(result.ok);
        REQUIRE(pipeline.get_status().sync.rejectedTotal <= TOLERATED_REJECTIONS);
    }
    SECTION("a start that fails") {
        CapturePipeline pipeline(makeRoomyConfig(directory.get_path()),
                                 makeSources(FOUR_CHANNELS, ENDLESS, fake_failure::open_fails), makeEncoder);
        REQUIRE(pipeline.start());
        // answers instead of waiting for ticks that never come
        REQUIRE_FALSE(pipeline.removeChannel());
        REQUIRE_FALSE(pipeline.wait().ok);
    }
}

TEST_CASE("CapturePipeline ends on a stop request while a channel is still coming") {
    TempDirectory directory("collector_pipeline_stop_while_joining");
    CapturePipeline pipeline(makeRoomyConfig(directory.get_path()), makeSources(3, ENDLESS), makeEncoder);
    REQUIRE(pipeline.start());
    REQUIRE(waitForLockedSets(pipeline, 5));
    std::unique_ptr<FakeVideoSource> slow = std::make_unique<FakeVideoSource>(ENDLESS, fake_failure::none);
    FakeVideoSource* fourth = slow.get();
    slow->openDelay = std::chrono::milliseconds(500);
    REQUIRE(pipeline.addChannel(std::move(slow)));

    pipeline.requestStop();
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();
    REQUIRE(result.ok);
    // it never came, and what it had opened was closed
    REQUIRE(pipeline.get_channel_count() == 3);
    REQUIRE(fourth->closeTotal.load() == 1);
    REQUIRE(status.storedPacketTotal == status.encodedSetTotal * 3);
    // a stop is no failure of the change
    REQUIRE_FALSE(pipeline.takeChannelChangeFailure());
}

TEST_CASE("CapturePipeline goes on capturing and encoding while the disk guard refuses every file") {
    constexpr uint64_t PICTURE_COUNT = 60;
    TempDirectory directory("collector_pipeline_disk_guard_start");
    pipeline_config config = makeConfig(directory.get_path());
    config.diskGuard = std::make_shared<DiskGuard>(90, []() {
        return std::optional<int>(95);
    });
    CapturePipeline pipeline(config, makeSources(TEST_CHANNEL_COUNT, PICTURE_COUNT), makeEncoder);
    REQUIRE(pipeline.start());
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();

    // user decision 2026-12-28: only the storing stops at the limit
    REQUIRE(result.ok);
    REQUIRE(status.encodedSetTotal > 0);
    REQUIRE(status.sync.rejectedTotal == 0);
    REQUIRE(status.storedPacketTotal == 0);
    REQUIRE(status.writeFailureTotal == status.encodedSetTotal * TEST_CHANNEL_COUNT);
    for (const channel_status& channel : status.channels) {
        REQUIRE_FALSE(channel.storing);
        REQUIRE(channel.writeFailureTotal == status.encodedSetTotal);
    }
    // the session folder and its index exist, and no video file was made
    REQUIRE(readIndex(status.sessionDirectory / "index.csv").empty());
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(status.sessionDirectory)) {
        CAPTURE(entry.path().string());
        REQUIRE(entry.path().extension() != ".h264");
    }
}

TEST_CASE("CapturePipeline finishes the files in progress and opens no other once the disk reaches the limit") {
    constexpr uint64_t PICTURE_COUNT = 90;  // 3 seconds, a new file every second
    TempDirectory directory("collector_pipeline_disk_guard_boundary");
    pipeline_config config = makeConfig(directory.get_path());
    // the first file of every channel is allowed: the disk is at the limit from the next question on
    const std::shared_ptr<std::atomic<int>> questions = std::make_shared<std::atomic<int>>(0);
    config.diskGuard = std::make_shared<DiskGuard>(90, [questions]() {
        const int question = questions->fetch_add(1) + 1;
        return std::optional<int>(question <= static_cast<int>(TEST_CHANNEL_COUNT) ? 40 : 95);
    });
    CapturePipeline pipeline(config, makeSources(TEST_CHANNEL_COUNT, PICTURE_COUNT), makeEncoder);
    REQUIRE(pipeline.start());
    const pipeline_result result = pipeline.wait();
    const pipeline_status status = pipeline.get_status();

    REQUIRE(result.ok);
    REQUIRE(status.encodedSetTotal > 60);
    // one more question found the limit; after that the disk is not asked again
    REQUIRE(questions->load() == static_cast<int>(TEST_CHANNEL_COUNT) + 1);

    const std::vector<index_row> rows = readIndex(status.sessionDirectory / "index.csv");
    std::vector<uint64_t> filesOf(TEST_CHANNEL_COUNT, 0);
    uint64_t indexedPackets = 0;
    for (const index_row& row : rows) {
        REQUIRE(row.channel < TEST_CHANNEL_COUNT);
        filesOf[row.channel] += 1;
        indexedPackets += row.packetCount;
    }
    for (const channel_status& channel : status.channels) {
        CAPTURE(channel.id);
        REQUIRE(filesOf[channel.id] == 1);
        REQUIRE_FALSE(channel.storing);
        REQUIRE(channel.writeFailureTotal > 0);
    }
    REQUIRE(indexedPackets == status.storedPacketTotal);
    REQUIRE(status.storedPacketTotal + status.writeFailureTotal == status.encodedSetTotal * TEST_CHANNEL_COUNT);
}
