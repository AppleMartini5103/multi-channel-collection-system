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

std::unique_ptr<StageContext> makeOpenContext(const pipeline_config& config, size_t channels = CHANNELS) {
    std::unique_ptr<StageContext> context = std::make_unique<StageContext>(config, channels);
    context->prepare();
    video_source_info info;
    info.width = 320;
    info.height = 240;
    for (size_t channel = 0; channel < channels; ++channel) {
        context->markChannelReady(channel, info);
    }
    return context;
}

// what the encode stage sends when a channel has left
void pushEndOfChannel(StageContext& context, size_t channel) {
    queued_packet item;
    item.channel = channel;
    item.endOfChannel = true;
    context.get_packet_queue().push(std::move(item));
}

// the channel column of every row of the index, in the order of the rows
std::vector<std::string> readIndexChannels(const std::filesystem::path& path) {
    std::vector<std::string> channels;
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);  // header
    while (std::getline(file, line)) {
        const size_t first = line.find(',');
        const size_t second = line.find(',', first + 1);
        if (first == std::string::npos || second == std::string::npos) {
            continue;
        }
        channels.push_back(line.substr(first + 1, second - first - 1));
    }
    return channels;
}

void pushPacket(StageContext& context, size_t channel, uint64_t tick, bool keyframe) {
    queued_packet item;
    item.channel = channel;
    item.packet.tick = tick;
    item.packet.keyframe = keyframe;
    item.packet.data = std::make_shared<const std::vector<uint8_t>>(PACKET_BYTES, static_cast<uint8_t>(channel));
    context.get_packet_queue().push(std::move(item));
}

void pushRecord(StageContext& context, uint64_t tick, std::vector<size_t> channels) {
    queued_packet item;
    unlocked_set_record record;
    record.tick = tick;
    record.verdict = sync_verdict::incomplete_set;
    record.storedChannels = std::move(channels);
    item.unlocked = std::move(record);
    context.get_packet_queue().push(std::move(item));
}

std::string readLine(const std::filesystem::path& path, size_t wanted) {
    std::ifstream file(path);
    std::string line;
    for (size_t number = 0; std::getline(file, line); ++number) {
        if (number == wanted) {
            return line;
        }
    }
    return "";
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

TEST_CASE("StoreStage in store mode lists the rejected sets in unlocked.csv and stores their packets") {
    TempDirectory directory("collector_store_stage_unlocked");
    pipeline_config config = makeConfig(directory.get_path());
    config.rejectedSet = rejected_set_policy::store;
    const std::unique_ptr<StageContext> context = makeOpenContext(config);
    for (size_t channel = 0; channel < CHANNELS; ++channel) {
        pushPacket(*context, channel, 0, true);
    }
    pushRecord(*context, 1, {0, 2});
    pushPacket(*context, 0, 1, false);
    pushPacket(*context, 2, 1, false);
    pushRecord(*context, 2, {1});
    pushPacket(*context, 1, 2, false);
    context->get_packet_queue().close();

    StoreStage stage(*context);
    stage.run();

    const pipeline_status status = context->get_status();
    // a record is no packet: it is neither stored nor a failure
    REQUIRE(status.storedPacketTotal == 6);
    REQUIRE(status.writeFailureTotal == 0);
    const std::filesystem::path list = status.sessionDirectory / "unlocked.csv";
    REQUIRE(countLines(list) == 3);
    REQUIRE(readLine(list, 0) == "tick,verdict,max_offset_us,stored_channels");
    REQUIRE(readLine(list, 1) == "1,incomplete_set,0,0;2");
    REQUIRE(readLine(list, 2) == "2,incomplete_set,0,1");
    context->requestStop();
}

TEST_CASE("StoreStage in store mode makes the list even when no set was rejected") {
    TempDirectory directory("collector_store_stage_unlocked_empty");
    pipeline_config config = makeConfig(directory.get_path());
    config.rejectedSet = rejected_set_policy::store;
    const std::unique_ptr<StageContext> context = makeOpenContext(config);
    pushPacket(*context, 0, 0, true);
    context->get_packet_queue().close();

    StoreStage stage(*context);
    stage.run();

    // the header alone says: this run was allowed to store rejected sets and had none
    REQUIRE(countLines(context->get_status().sessionDirectory / "unlocked.csv") == 1);
    context->requestStop();
}

TEST_CASE("StoreStage in drop mode makes no list and ignores a record") {
    TempDirectory directory("collector_store_stage_no_list");
    const std::unique_ptr<StageContext> context = makeOpenContext(makeConfig(directory.get_path()));
    pushPacket(*context, 0, 0, true);
    pushRecord(*context, 1, {0});
    pushPacket(*context, 0, 1, false);
    context->get_packet_queue().close();

    StoreStage stage(*context);
    stage.run();

    const pipeline_status status = context->get_status();
    REQUIRE(status.storedPacketTotal == 2);
    REQUIRE(status.writeFailureTotal == 0);
    REQUIRE_FALSE(std::filesystem::exists(status.sessionDirectory / "unlocked.csv"));
    context->requestStop();
}

TEST_CASE("StoreStage closes the file of a channel that has left when it is told, and keeps the others open") {
    TempDirectory directory("collector_store_stage_leave");
    const std::unique_ptr<StageContext> context = makeOpenContext(makeConfig(directory.get_path()), 4);
    for (uint64_t tick = 0; tick < 2; ++tick) {
        for (size_t channel = 0; channel < 4; ++channel) {
            pushPacket(*context, channel, tick, tick == 0);
        }
    }
    pushEndOfChannel(*context, 3);
    for (uint64_t tick = 2; tick < 5; ++tick) {
        for (size_t channel = 0; channel < 3; ++channel) {
            pushPacket(*context, channel, tick, false);
        }
    }
    context->get_packet_queue().close();

    StoreStage stage(*context);
    stage.run();

    const pipeline_status status = context->get_status();
    // the mark is no packet
    REQUIRE(status.storedPacketTotal == 8 + 9);
    REQUIRE(status.writeFailureTotal == 0);
    // the file of channel 3 was closed first: the others were closed when the run ended
    REQUIRE(readIndexChannels(status.sessionDirectory / "index.csv") == std::vector<std::string>{"3", "0", "1", "2"});
    REQUIRE(status.closedFiles.size() == 4);
    REQUIRE(status.closedFiles[0].find("ch3_") != std::string::npos);
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(status.sessionDirectory)) {
        if (entry.path().extension() != ".h264") {
            continue;
        }
        const bool ofFourth = entry.path().filename().string().rfind("ch3_", 0) == 0;
        REQUIRE(entry.file_size() == PACKET_BYTES * (ofFourth ? 2 : 5));
    }
    context->requestStop();
}

TEST_CASE("StoreStage opens a new file for a channel that comes back") {
    TempDirectory directory("collector_store_stage_return");
    const std::unique_ptr<StageContext> context = makeOpenContext(makeConfig(directory.get_path()), 4);
    for (size_t channel = 0; channel < 4; ++channel) {
        pushPacket(*context, channel, 0, true);
    }
    pushEndOfChannel(*context, 3);
    for (size_t channel = 0; channel < 3; ++channel) {
        pushPacket(*context, channel, 1, false);
    }
    for (size_t channel = 0; channel < 4; ++channel) {
        pushPacket(*context, channel, 2, channel == 3);
    }
    context->get_packet_queue().close();

    StoreStage stage(*context);
    stage.run();

    const pipeline_status status = context->get_status();
    REQUIRE(status.storedPacketTotal == 11);
    REQUIRE(status.writeFailureTotal == 0);
    // channel 3 has two files, one before it left and one after it came back
    REQUIRE(readIndexChannels(status.sessionDirectory / "index.csv") ==
            std::vector<std::string>{"3", "0", "1", "2", "3"});
    size_t filesOfFourth = 0;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(status.sessionDirectory)) {
        if (entry.path().filename().string().rfind("ch3_", 0) == 0) {
            filesOfFourth += 1;
            REQUIRE(entry.file_size() == PACKET_BYTES);
        }
    }
    REQUIRE(filesOfFourth == 2);
    context->requestStop();
}

TEST_CASE("StoreStage refuses an end mark for a channel that does not exist, and does nothing for one without a file") {
    TempDirectory directory("collector_store_stage_bad_mark");
    const std::unique_ptr<StageContext> context = makeOpenContext(makeConfig(directory.get_path()));
    pushPacket(*context, 0, 0, true);
    // P3: the channel of the mark travelled through the queue
    pushEndOfChannel(*context, 9);
    // channel 2 has stored nothing yet
    pushEndOfChannel(*context, 2);
    pushPacket(*context, 0, 1, false);
    context->get_packet_queue().close();

    StoreStage stage(*context);
    stage.run();

    const pipeline_status status = context->get_status();
    REQUIRE(status.storedPacketTotal == 2);
    // the bad mark is counted like a bad packet
    REQUIRE(status.writeFailureTotal == 1);
    REQUIRE(readIndexChannels(status.sessionDirectory / "index.csv") == std::vector<std::string>{"0"});
    context->requestStop();
}
