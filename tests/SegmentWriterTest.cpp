#include <cstddef>
#include <cstdint>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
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

// what the fake files of one test did, and when they are told to fail
struct file_script {
    int openCalls = 0;
    int writeCalls = 0;
    int closeCalls = 0;
    int syncCalls = 0;
    bool failSync = false;
    std::vector<std::string> calls;  // open, sync and close in the order they came
    std::vector<uint64_t> truncatedTo;
    int failOpenFrom = -1;   // open call number (from 1) at which opening starts to fail; -1 never
    int failOpenUntil = -1;  // last open call number that fails; -1 means every later one fails too
    int failWriteFrom = -1;  // the same for write calls
    int failWriteUntil = -1;
};

bool isFailing(int call, int from, int until) {
    return from >= 0 && call >= from && (until < 0 || call <= until);
}

// a file that keeps no bytes and fails when the script says so. opening leaves an empty file
// behind, so the writer sees the name as taken the way it does with a real file
class ScriptedFile : public ISegmentFile {
public:
    explicit ScriptedFile(std::shared_ptr<file_script> script)
        : _script(std::move(script)) {
    }

    bool open(const std::filesystem::path& path) override {
        _script->openCalls += 1;
        if (isFailing(_script->openCalls, _script->failOpenFrom, _script->failOpenUntil)) {
            return false;
        }
        const std::ofstream marker(path);
        _script->calls.emplace_back("open");
        return true;
    }

    bool sync() override {
        _script->syncCalls += 1;
        _script->calls.emplace_back("sync");
        return !_script->failSync;
    }

    bool write(const std::vector<uint8_t>& /*bytes*/) override {
        _script->writeCalls += 1;
        return !isFailing(_script->writeCalls, _script->failWriteFrom, _script->failWriteUntil);
    }

    bool truncate(uint64_t length) override {
        _script->truncatedTo.push_back(length);
        return true;
    }

    void close() override {
        _script->closeCalls += 1;
        _script->calls.emplace_back("close");
    }

private:
    std::shared_ptr<file_script> _script;
};

segment_writer_config makeScriptedConfig(const std::filesystem::path& directory,
                                         const std::shared_ptr<file_script>& script) {
    segment_writer_config config = makeConfig(directory, segment_cut_mode::force_keyframe);
    config.makeFile = [script]() {
        return std::make_unique<ScriptedFile>(script);
    };
    return config;
}

// a guard whose disk usage the test sets. calls counts how often the disk was asked
struct guarded_disk {
    std::shared_ptr<int> percent = std::make_shared<int>(0);
    std::shared_ptr<int> calls = std::make_shared<int>(0);
    std::shared_ptr<DiskGuard> guard;
};

guarded_disk makeGuardedDisk(int percent, int stopPercent) {
    guarded_disk disk;
    *disk.percent = percent;
    disk.guard = std::make_shared<DiskGuard>(stopPercent, [usage = disk.percent, calls = disk.calls]() {
        *calls += 1;
        return std::optional<int>(*usage);
    });
    return disk;
}

size_t countFiles(const std::filesystem::path& directory) {
    size_t files = 0;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(directory)) {
        static_cast<void>(entry);
        files += 1;
    }
    return files;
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

TEST_CASE("SegmentWriter closes the file a write failed on and keeps what was written") {
    TempDirectory directory("collector_segment_writer_fail_keep");
    const std::shared_ptr<file_script> script = std::make_shared<file_script>();
    script->failWriteFrom = 3;
    script->failWriteUntil = 3;
    SegmentWriter writer(makeScriptedConfig(directory.get_path(), script));
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    REQUIRE(writer.write(makePacket(1, false), closed));
    REQUIRE(writer.isStoring());
    REQUIRE_FALSE(writer.write(makePacket(2, false), closed));

    REQUIRE_FALSE(writer.isStoring());
    REQUIRE(writer.get_failure_total() == 1);
    // the file ends after the last whole packet, is closed and goes to the index
    REQUIRE(script->truncatedTo == std::vector<uint64_t>{2 * TEST_PACKET_BYTES});
    REQUIRE(script->closeCalls == 1);
    REQUIRE(closed.size() == 1);
    REQUIRE(closed[0].packetCount == 2);
    REQUIRE(closed[0].byteCount == 2 * TEST_PACKET_BYTES);
    REQUIRE(closed[0].lastTick == 1);
}

TEST_CASE("SegmentWriter drops packets until the next keyframe after a failure, then stores again") {
    TempDirectory directory("collector_segment_writer_fail_resume");
    const std::shared_ptr<file_script> script = std::make_shared<file_script>();
    script->failWriteFrom = 2;
    script->failWriteUntil = 2;
    SegmentWriter writer(makeScriptedConfig(directory.get_path(), script));
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    REQUIRE_FALSE(writer.write(makePacket(1, false), closed));
    REQUIRE(writer.needsKeyframe());

    // a picture that depends on the lost one is not written and no file is opened for it
    REQUIRE_FALSE(writer.write(makePacket(2, false), closed));
    REQUIRE_FALSE(writer.write(makePacket(3, false), closed));
    REQUIRE(script->openCalls == 1);
    REQUIRE(script->writeCalls == 2);
    REQUIRE(writer.get_failure_total() == 3);

    // the keyframe starts a new file inside the same segment
    REQUIRE(writer.write(makePacket(4, true), closed));
    REQUIRE(writer.isStoring());
    REQUIRE_FALSE(writer.needsKeyframe());
    REQUIRE(script->openCalls == 2);
    REQUIRE(writer.write(makePacket(5, false), closed));
    REQUIRE(writer.get_failure_total() == 3);

    writer.close(closed);
    REQUIRE(closed.size() == 2);
    REQUIRE(closed[0].segment == closed[1].segment);
    REQUIRE(closed[0].fileName != closed[1].fileName);
    REQUIRE(closed[1].firstTick == 4);
    REQUIRE(closed[1].startsWithKeyframe);
    REQUIRE(closed[1].packetCount == 2);
}

TEST_CASE("SegmentWriter waits for a keyframe after a failure in plain cut mode as well") {
    TempDirectory directory("collector_segment_writer_fail_plain");
    const std::shared_ptr<file_script> script = std::make_shared<file_script>();
    script->failWriteFrom = 2;
    script->failWriteUntil = 2;
    segment_writer_config config = makeScriptedConfig(directory.get_path(), script);
    config.cutMode = segment_cut_mode::plain_cut;
    SegmentWriter writer(config);
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    REQUIRE_FALSE(writer.write(makePacket(1, false), closed));
    // tick 30 is the next segment: plain cut would start a file here, the failure forbids it
    REQUIRE_FALSE(writer.write(makePacket(TEST_SEGMENT_TICKS, false), closed));
    REQUIRE(script->openCalls == 1);
    REQUIRE(writer.write(makePacket(TEST_SEGMENT_TICKS + 1, true), closed));
}

TEST_CASE("SegmentWriter leaves no record of a file whose first write failed") {
    TempDirectory directory("collector_segment_writer_fail_first");
    const std::shared_ptr<file_script> script = std::make_shared<file_script>();
    script->failWriteFrom = 1;
    script->failWriteUntil = 1;
    SegmentWriter writer(makeScriptedConfig(directory.get_path(), script));
    std::vector<segment_record> closed;

    REQUIRE_FALSE(writer.write(makePacket(0, true), closed));
    REQUIRE(closed.empty());
    REQUIRE(script->closeCalls == 1);
    REQUIRE_FALSE(writer.isStoring());

    writer.close(closed);
    REQUIRE(closed.empty());
}

TEST_CASE("SegmentWriter keeps trying at every keyframe while the file cannot be opened") {
    TempDirectory directory("collector_segment_writer_fail_open");
    const std::shared_ptr<file_script> script = std::make_shared<file_script>();
    script->failOpenFrom = 1;
    script->failOpenUntil = 3;
    SegmentWriter writer(makeScriptedConfig(directory.get_path(), script));
    std::vector<segment_record> closed;

    REQUIRE_FALSE(writer.write(makePacket(0, true), closed));
    REQUIRE_FALSE(writer.isStoring());
    REQUIRE_FALSE(writer.write(makePacket(1, false), closed));
    REQUIRE(script->openCalls == 1);
    REQUIRE_FALSE(writer.write(makePacket(2, true), closed));
    REQUIRE_FALSE(writer.write(makePacket(3, true), closed));
    REQUIRE(script->openCalls == 3);
    REQUIRE(writer.get_failure_total() == 4);
    REQUIRE(closed.empty());

    REQUIRE(writer.write(makePacket(4, true), closed));
    REQUIRE(writer.isStoring());
    REQUIRE(script->openCalls == 4);
}

TEST_CASE("SegmentWriter survives a disk that stays full and closes cleanly") {
    TempDirectory directory("collector_segment_writer_fail_stay");
    const std::shared_ptr<file_script> script = std::make_shared<file_script>();
    script->failWriteFrom = 1;
    SegmentWriter writer(makeScriptedConfig(directory.get_path(), script));
    std::vector<segment_record> closed;

    for (uint64_t tick = 0; tick < 3 * TEST_SEGMENT_TICKS; ++tick) {
        REQUIRE_FALSE(writer.write(makePacket(tick, tick % 10 == 0), closed));
    }
    REQUIRE(writer.get_failure_total() == 3 * TEST_SEGMENT_TICKS);
    // one attempt per keyframe, each opened and closed again
    REQUIRE(script->openCalls == 9);
    REQUIRE(script->closeCalls == 9);
    REQUIRE(closed.empty());

    writer.close(closed);
    REQUIRE(closed.empty());
}

TEST_CASE("SegmentWriter counts a refused packet as a failure without leaving the storing state") {
    TempDirectory directory("collector_segment_writer_fail_refused");
    SegmentWriter writer(makeConfig(directory.get_path(), segment_cut_mode::force_keyframe));
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    REQUIRE_FALSE(writer.write(encoded_packet{}, closed));
    REQUIRE(writer.get_failure_total() == 1);
    REQUIRE(writer.isStoring());
    REQUIRE(writer.write(makePacket(1, false), closed));
}

TEST_CASE("SegmentWriter writes a real file again after the directory comes back") {
    TempDirectory directory("collector_segment_writer_fail_real");
    const std::filesystem::path target = directory.get_path() / "later";
    SegmentWriter writer(makeConfig(target, segment_cut_mode::force_keyframe));
    std::vector<segment_record> closed;

    REQUIRE_FALSE(writer.write(makePacket(0, true), closed));
    REQUIRE_FALSE(writer.write(makePacket(1, false), closed));

    std::filesystem::create_directories(target);
    REQUIRE_FALSE(writer.write(makePacket(2, false), closed));
    REQUIRE(writer.write(makePacket(3, true), closed));
    REQUIRE(writer.write(makePacket(4, false), closed));
    writer.close(closed);

    REQUIRE(closed.size() == 1);
    REQUIRE(closed[0].packetCount == 2);
    REQUIRE(std::filesystem::file_size(target / closed[0].fileName) == 2 * TEST_PACKET_BYTES);
}

TEST_CASE("SegmentWriter hands a file to the disk before it closes it, at a boundary and at the end") {
    TempDirectory directory("collector_segment_writer_sync");
    const std::shared_ptr<file_script> script = std::make_shared<file_script>();
    SegmentWriter writer(makeScriptedConfig(directory.get_path(), script));
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    REQUIRE(writer.write(makePacket(1, false), closed));
    REQUIRE(script->syncCalls == 0);  // not per packet

    REQUIRE(writer.write(makePacket(TEST_SEGMENT_TICKS, true), closed));
    REQUIRE(script->calls == std::vector<std::string>{"open", "sync", "close", "open"});

    writer.close(closed);
    REQUIRE(script->calls == std::vector<std::string>{"open", "sync", "close", "open", "sync", "close"});
    REQUIRE(closed.size() == 2);
}

TEST_CASE("SegmentWriter hands the kept part of a failed file to the disk, and nothing of a removed one") {
    TempDirectory directory("collector_segment_writer_sync_fail");
    const std::shared_ptr<file_script> script = std::make_shared<file_script>();
    script->failWriteFrom = 2;
    script->failWriteUntil = 3;
    SegmentWriter writer(makeScriptedConfig(directory.get_path(), script));
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    REQUIRE_FALSE(writer.write(makePacket(1, false), closed));
    REQUIRE(script->calls == std::vector<std::string>{"open", "sync", "close"});

    // the next file fails on its first write: it is removed, so there is nothing to keep
    REQUIRE_FALSE(writer.write(makePacket(2, true), closed));
    REQUIRE(script->calls == std::vector<std::string>{"open", "sync", "close", "open", "close"});
}

TEST_CASE("SegmentWriter still closes and records a file the disk did not confirm") {
    TempDirectory directory("collector_segment_writer_sync_refused");
    const std::shared_ptr<file_script> script = std::make_shared<file_script>();
    script->failSync = true;
    SegmentWriter writer(makeScriptedConfig(directory.get_path(), script));
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    writer.close(closed);
    REQUIRE(script->closeCalls == 1);
    REQUIRE(closed.size() == 1);
    REQUIRE(closed[0].packetCount == 1);
    REQUIRE(writer.isStoring());
}

TEST_CASE("SegmentWriter opens no new file once the disk guard refuses and keeps the file before it") {
    TempDirectory directory("collector_segment_writer_guard_boundary");
    const guarded_disk disk = makeGuardedDisk(50, 90);
    segment_writer_config config = makeConfig(directory.get_path(), segment_cut_mode::force_keyframe);
    config.diskGuard = disk.guard;
    SegmentWriter writer(config);
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    REQUIRE(writer.write(makePacket(29, false), closed));
    *disk.percent = 95;
    // the file in progress is not cut short: the disk is asked only when a file is opened
    REQUIRE(writer.write(makePacket(30, false), closed));
    CHECK(writer.isStoring());

    CHECK_FALSE(writer.write(makePacket(31, true), closed));
    REQUIRE(closed.size() == 1);
    CHECK(closed[0].packetCount == 3);
    CHECK_FALSE(writer.isStoring());
    // no keyframe is asked for: the storing does not come back by itself
    CHECK_FALSE(writer.needsKeyframe());
    CHECK(writer.get_failure_total() == 1);

    *disk.percent = 10;
    CHECK_FALSE(writer.write(makePacket(32, false), closed));
    CHECK_FALSE(writer.write(makePacket(61, true), closed));
    CHECK(writer.get_failure_total() == 3);
    CHECK(*disk.calls == 2);

    writer.close(closed);
    CHECK(closed.size() == 1);
    CHECK(countFiles(directory.get_path()) == 1);
}

TEST_CASE("SegmentWriter stores nothing when the disk is at the limit from the start") {
    TempDirectory directory("collector_segment_writer_guard_start");
    const guarded_disk disk = makeGuardedDisk(90, 90);
    segment_writer_config config = makeConfig(directory.get_path(), segment_cut_mode::force_keyframe);
    config.diskGuard = disk.guard;
    SegmentWriter writer(config);
    std::vector<segment_record> closed;

    CHECK_FALSE(writer.write(makePacket(0, true), closed));
    CHECK_FALSE(writer.write(makePacket(1, false), closed));
    CHECK_FALSE(writer.isStoring());
    CHECK_FALSE(writer.needsKeyframe());
    CHECK(writer.get_failure_total() == 2);
    writer.close(closed);
    CHECK(closed.empty());
    CHECK(countFiles(directory.get_path()) == 0);
}

TEST_CASE("SegmentWriter asks the disk guard once for a file, not for every packet") {
    TempDirectory directory("collector_segment_writer_guard_calls");
    const guarded_disk disk = makeGuardedDisk(10, 90);
    segment_writer_config config = makeConfig(directory.get_path(), segment_cut_mode::force_keyframe);
    config.diskGuard = disk.guard;
    SegmentWriter writer(config);
    std::vector<segment_record> closed;

    for (uint64_t tick = 0; tick < 10; tick++) {
        REQUIRE(writer.write(makePacket(tick, tick == 0), closed));
    }
    CHECK(*disk.calls == 1);
    REQUIRE(writer.write(makePacket(31, true), closed));
    CHECK(*disk.calls == 2);
}

TEST_CASE("SegmentWriter stopped by one channel's guard answer stops the other channel at its next file") {
    TempDirectory directory("collector_segment_writer_guard_shared");
    const guarded_disk disk = makeGuardedDisk(50, 90);
    segment_writer_config first = makeConfig(directory.get_path(), segment_cut_mode::force_keyframe);
    first.diskGuard = disk.guard;
    segment_writer_config second = first;
    second.channel = 3;
    SegmentWriter firstWriter(first);
    SegmentWriter secondWriter(second);
    std::vector<segment_record> closed;

    REQUIRE(firstWriter.write(makePacket(0, true), closed));
    REQUIRE(secondWriter.write(makePacket(0, true), closed));
    *disk.percent = 99;
    CHECK_FALSE(firstWriter.write(makePacket(31, true), closed));
    // the usage is low again, yet the guard stays stopped for every writer of the session
    *disk.percent = 5;
    CHECK_FALSE(secondWriter.write(makePacket(31, true), closed));
    CHECK_FALSE(secondWriter.isStoring());
    CHECK(closed.size() == 2);
}

TEST_CASE("SegmentWriter does not come back after a write failure once the disk guard stopped") {
    TempDirectory directory("collector_segment_writer_guard_after_failure");
    const std::shared_ptr<file_script> script = std::make_shared<file_script>();
    script->failWriteFrom = 2;
    script->failWriteUntil = 2;
    const guarded_disk disk = makeGuardedDisk(50, 90);
    segment_writer_config config = makeScriptedConfig(directory.get_path(), script);
    config.diskGuard = disk.guard;
    SegmentWriter writer(config);
    std::vector<segment_record> closed;

    REQUIRE(writer.write(makePacket(0, true), closed));
    CHECK_FALSE(writer.write(makePacket(1, false), closed));
    // a write failed: the writer waits for a keyframe, as before
    CHECK(writer.needsKeyframe());
    *disk.percent = 93;
    CHECK_FALSE(writer.write(makePacket(2, true), closed));
    CHECK_FALSE(writer.needsKeyframe());
    CHECK_FALSE(writer.isStoring());
    CHECK(script->openCalls == 1);
}
