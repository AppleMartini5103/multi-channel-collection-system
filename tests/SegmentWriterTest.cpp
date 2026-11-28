#include <cstddef>
#include <cstdint>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "storage/SegmentWriter.h"

namespace {

constexpr int TEST_FPS = 30;
constexpr uint64_t TEST_SEGMENT_TICKS = 30;  // one second per file
constexpr size_t TEST_PACKET_BYTES = 100;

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

segment_writer_config makeConfig(const std::filesystem::path& directory, segment_cut_mode cutMode) {
    segment_writer_config config;
    config.directory = directory;
    config.channel = 2;
    config.fps = TEST_FPS;
    config.segmentTicks = TEST_SEGMENT_TICKS;
    config.cutMode = cutMode;
    config.tickZeroTime = std::chrono::system_clock::now();
    return config;
}

encoded_packet makePacket(uint64_t tick, bool keyframe) {
    encoded_packet packet;
    packet.tick = tick;
    packet.keyframe = keyframe;
    packet.data = std::make_shared<const std::vector<uint8_t>>(TEST_PACKET_BYTES, static_cast<uint8_t>(tick & 0xFF));
    return packet;
}

}  // namespace

TEST_CASE("SegmentWriter starts a new file at the keyframe after the boundary") {
    TempDirectory directory("collector_segment_writer_keyframe");
    SegmentWriter writer(makeConfig(directory.get_path(), segment_cut_mode::force_keyframe));
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    REQUIRE(writer.write(makePacket(29, false), closed));
    // past the boundary but not a keyframe: it still belongs to the first file
    REQUIRE(writer.write(makePacket(30, false), closed));
    REQUIRE(closed.empty());
    REQUIRE(writer.write(makePacket(31, true), closed));

    REQUIRE(closed.size() == 1);
    REQUIRE(closed[0].segment == 0);
    REQUIRE(closed[0].channel == 2);
    REQUIRE(closed[0].firstTick == 0);
    REQUIRE(closed[0].lastTick == 30);
    REQUIRE(closed[0].packetCount == 3);
    REQUIRE(closed[0].byteCount == 3 * TEST_PACKET_BYTES);
    REQUIRE(closed[0].startsWithKeyframe);
    REQUIRE(std::filesystem::file_size(directory.get_path() / closed[0].fileName) == 3 * TEST_PACKET_BYTES);

    writer.close(closed);
    REQUIRE(closed.size() == 2);
    REQUIRE(closed[1].segment == 1);
    REQUIRE(closed[1].firstTick == 31);
    REQUIRE(closed[1].startsWithKeyframe);
    REQUIRE(closed[1].fileName != closed[0].fileName);
}

TEST_CASE("SegmentWriter cuts at the boundary itself in plain cut mode") {
    TempDirectory directory("collector_segment_writer_plain");
    SegmentWriter writer(makeConfig(directory.get_path(), segment_cut_mode::plain_cut));
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    REQUIRE(writer.write(makePacket(29, false), closed));
    REQUIRE(writer.write(makePacket(30, false), closed));

    REQUIRE(closed.size() == 1);
    REQUIRE(closed[0].lastTick == 29);
    writer.close(closed);
    REQUIRE(closed.size() == 2);
    REQUIRE(closed[1].firstTick == 30);
    REQUIRE_FALSE(closed[1].startsWithKeyframe);
    REQUIRE(closed[1].cutMode == segment_cut_mode::plain_cut);
}

TEST_CASE("SegmentWriter names the file after the channel and the start time") {
    TempDirectory directory("collector_segment_writer_name");
    SegmentWriter writer(makeConfig(directory.get_path(), segment_cut_mode::force_keyframe));
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    writer.close(closed);

    REQUIRE(closed.size() == 1);
    const std::string& name = closed[0].fileName;
    // ch2_YYYYMMDD_HHMMSS.h264
    REQUIRE(name.size() == 24);
    REQUIRE(name.substr(0, 4) == "ch2_");
    REQUIRE(name[12] == '_');
    REQUIRE(name.substr(19) == ".h264");
}

TEST_CASE("SegmentWriter keeps both files when two segments start in the same second") {
    TempDirectory directory("collector_segment_writer_collision");
    segment_writer_config config = makeConfig(directory.get_path(), segment_cut_mode::plain_cut);
    config.segmentTicks = 1;  // 30 files per second
    SegmentWriter writer(config);
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    REQUIRE(writer.write(makePacket(1, false), closed));
    writer.close(closed);

    REQUIRE(closed.size() == 2);
    REQUIRE(closed[0].fileName != closed[1].fileName);
    REQUIRE(std::filesystem::exists(directory.get_path() / closed[0].fileName));
    REQUIRE(std::filesystem::exists(directory.get_path() / closed[1].fileName));
}

TEST_CASE("SegmentWriter refuses an empty packet") {
    TempDirectory directory("collector_segment_writer_empty");
    SegmentWriter writer(makeConfig(directory.get_path(), segment_cut_mode::force_keyframe));
    std::vector<segment_record> closed;

    encoded_packet packet;
    REQUIRE_FALSE(writer.write(packet, closed));
    packet.data = std::make_shared<const std::vector<uint8_t>>();
    REQUIRE_FALSE(writer.write(packet, closed));
}

TEST_CASE("SegmentWriter fails when the directory does not exist") {
    TempDirectory directory("collector_segment_writer_missing");
    SegmentWriter writer(makeConfig(directory.get_path() / "missing", segment_cut_mode::force_keyframe));
    std::vector<segment_record> closed;
    REQUIRE_FALSE(writer.write(makePacket(0, true), closed));
}
