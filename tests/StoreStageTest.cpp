#include <cstdint>

#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "pipeline/StageContext.h"
#include "pipeline/StoreStage.h"
#include "storage/ISegmentFile.h"

namespace {

constexpr size_t CHANNELS = 3;
constexpr int FPS = 30;
constexpr size_t PACKET_BYTES = 100;

// a directory in the temp folder that is removed at the end of the test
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

// opens, and fails every write
class DeadFile final : public ISegmentFile {
public:
    bool open(const std::filesystem::path& path) override {
        const std::ofstream marker(path);
        return true;
    }
    bool write(const std::vector<uint8_t>&) override {
        return false;
    }
    bool truncate(uint64_t) override {
        return true;
    }
    bool sync() override {
        return true;
    }
    void close() override {
    }
};

pipeline_config makeConfig(const std::filesystem::path& outputRoot) {
    pipeline_config config;
    config.collectorId = "test";
    config.fps = FPS;
    config.frameQueueCapacity = 64;
    config.packetQueueCapacity = 64;
    config.segmentSeconds = 180;
    config.outputRoot = outputRoot;
    return config;
}

std::unique_ptr<StageContext> makeOpenContext(const pipeline_config& config) {
    std::unique_ptr<StageContext> context = std::make_unique<StageContext>(config, CHANNELS);
    context->prepare();
    video_source_info info;
    info.width = 320;
    info.height = 240;
    for (size_t channel = 0; channel < CHANNELS; ++channel) {
        context->markChannelReady(channel, info);
    }
    return context;
}

void pushPacket(StageContext& context, size_t channel, uint64_t tick, bool keyframe) {
    queued_packet item;
    item.channel = channel;
    item.packet.tick = tick;
    item.packet.keyframe = keyframe;
    item.packet.data = std::make_shared<const std::vector<uint8_t>>(PACKET_BYTES, static_cast<uint8_t>(channel));
    context.get_packet_queue().push(std::move(item));
}

size_t countLines(const std::filesystem::path& path) {
    std::ifstream file(path);
    std::string line;
    size_t count = 0;
    while (std::getline(file, line)) {
        count += 1;
    }
    return count;
}

}  // namespace

TEST_CASE("StoreStage writes every channel into its own file and lists the files in the index") {
    TempDirectory directory("collector_store_stage");
    const std::unique_ptr<StageContext> context = makeOpenContext(makeConfig(directory.get_path()));
    for (uint64_t tick = 0; tick < 3; ++tick) {
        for (size_t channel = 0; channel < CHANNELS; ++channel) {
            pushPacket(*context, channel, tick, tick == 0);
        }
    }
    context->get_packet_queue().close();

    StoreStage stage(*context);
    stage.run();

    const pipeline_status status = context->get_status();
    REQUIRE(status.storedPacketTotal == 9);
    REQUIRE(status.writeFailureTotal == 0);
    REQUIRE(status.closedFiles.size() == CHANNELS);
    REQUIRE(std::filesystem::is_directory(status.sessionDirectory));
    REQUIRE(countLines(status.sessionDirectory / "index.csv") == CHANNELS + 1);
    size_t videoFiles = 0;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(status.sessionDirectory)) {
        if (entry.path().extension() == ".h264") {
            videoFiles += 1;
            REQUIRE(entry.file_size() == PACKET_BYTES * 3);
        }
    }
    REQUIRE(videoFiles == CHANNELS);
    context->requestStop();
}

TEST_CASE("StoreStage refuses a packet of a channel that does not exist and stores the rest") {
    TempDirectory directory("collector_store_stage_bad_channel");
    const std::unique_ptr<StageContext> context = makeOpenContext(makeConfig(directory.get_path()));
    pushPacket(*context, 0, 0, true);
    pushPacket(*context, CHANNELS, 0, true);
    pushPacket(*context, 1000, 0, true);
    pushPacket(*context, 1, 0, true);
    context->get_packet_queue().close();

    StoreStage stage(*context);
    stage.run();

    const pipeline_status status = context->get_status();
    REQUIRE(status.storedPacketTotal == 2);
    REQUIRE(status.writeFailureTotal == 2);
    context->requestStop();
}

TEST_CASE("StoreStage asks for a keyframe of the channel whose write failed, and of no other") {
    TempDirectory directory("collector_store_stage_failure");
    pipeline_config config = makeConfig(directory.get_path());
    config.segmentFileFactory = []() -> std::unique_ptr<ISegmentFile> {
        return std::make_unique<DeadFile>();
    };
    const std::unique_ptr<StageContext> context = makeOpenContext(config);
    pushPacket(*context, 1, 0, true);
    context->get_packet_queue().close();

    StoreStage stage(*context);
    stage.run();

    const pipeline_status status = context->get_status();
    REQUIRE(status.storedPacketTotal == 0);
    REQUIRE(status.writeFailureTotal == 1);
    REQUIRE_FALSE(status.channels[1].storing);
    REQUIRE(status.channels[1].writeFailureTotal == 1);
    REQUIRE(status.channels[0].storing);
    REQUIRE(context->takeKeyframeRequest(1));
    REQUIRE_FALSE(context->takeKeyframeRequest(0));
    REQUIRE_FALSE(context->takeKeyframeRequest(2));
    context->requestStop();
}

TEST_CASE("StoreStage ends with an error when the output folder cannot be made") {
    TempDirectory directory("collector_store_stage_no_folder");
    const std::filesystem::path blocker = directory.get_path() / "a_file";
    {
        const std::ofstream file(blocker);
    }
    const std::unique_ptr<StageContext> context = makeOpenContext(makeConfig(blocker));
    pushPacket(*context, 0, 0, true);
    context->get_packet_queue().close();

    StoreStage stage(*context);
    REQUIRE_THROWS_AS(stage.run(), std::runtime_error);
    context->requestStop();
}

TEST_CASE("StoreStage empties its queue and writes nothing when the run never started") {
    TempDirectory directory("collector_store_stage_no_start");
    StageContext context(makeConfig(directory.get_path()), CHANNELS);
    context.prepare();
    pushPacket(context, 0, 0, true);
    context.get_packet_queue().close();
    context.failGate();

    StoreStage stage(context);
    stage.run();

    REQUIRE(context.get_packet_queue().get_stats().size == 0);
    REQUIRE(std::filesystem::is_empty(directory.get_path()));
}
