#include <cstdint>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "storage/UnlockedFile.h"

namespace {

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

std::vector<std::string> readLines(const std::filesystem::path& path) {
    std::ifstream file(path);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(file, line)) {
        lines.push_back(line);
    }
    return lines;
}

unlocked_set_record makeRecord(uint64_t tick, sync_verdict verdict, std::chrono::microseconds offset,
                               std::vector<size_t> channels) {
    unlocked_set_record record;
    record.tick = tick;
    record.verdict = verdict;
    record.maxOffset = offset;
    record.storedChannels = std::move(channels);
    return record;
}

}  // namespace

TEST_CASE("UnlockedFile writes its header and one row per set") {
    TempDirectory directory("collector_unlocked_file");
    const std::filesystem::path path = directory.get_path() / "unlocked.csv";
    UnlockedFile file;
    REQUIRE(file.open(path));
    REQUIRE(file.append(makeRecord(12, sync_verdict::offset_exceeded, std::chrono::microseconds(2352), {0, 1, 2, 3})));
    REQUIRE(file.append(makeRecord(13, sync_verdict::incomplete_set, std::chrono::microseconds(0), {0, 3})));
    REQUIRE(file.append(makeRecord(14, sync_verdict::incomplete_set, std::chrono::microseconds(0), {2})));
    REQUIRE(file.get_row_total() == 3);
    REQUIRE(file.sync());
    file.close();

    const std::vector<std::string> lines = readLines(path);
    REQUIRE(lines.size() == 4);
    REQUIRE(lines[0] == "tick,verdict,max_offset_us,stored_channels");
    REQUIRE(lines[1] == "12,offset_exceeded,2352,0;1;2;3");
    REQUIRE(lines[2] == "13,incomplete_set,0,0;3");
    REQUIRE(lines[3] == "14,incomplete_set,0,2");
}

TEST_CASE("UnlockedFile writes a set without a stored channel with an empty last column") {
    TempDirectory directory("collector_unlocked_file_empty");
    const std::filesystem::path path = directory.get_path() / "unlocked.csv";
    UnlockedFile file;
    REQUIRE(file.open(path));
    REQUIRE(file.append(makeRecord(7, sync_verdict::tick_mismatch, std::chrono::microseconds(5), {})));
    file.close();
    const std::vector<std::string> lines = readLines(path);
    REQUIRE(lines.size() == 2);
    REQUIRE(lines[1] == "7,tick_mismatch,5,");
}

TEST_CASE("UnlockedFile refuses rows while it is not open") {
    TempDirectory directory("collector_unlocked_file_closed");
    UnlockedFile file;
    REQUIRE_FALSE(file.append(makeRecord(1, sync_verdict::incomplete_set, std::chrono::microseconds(0), {0})));
    REQUIRE_FALSE(file.sync());
    file.close();  // harmless

    REQUIRE(file.open(directory.get_path() / "unlocked.csv"));
    file.close();
    file.close();
    REQUIRE_FALSE(file.append(makeRecord(1, sync_verdict::incomplete_set, std::chrono::microseconds(0), {0})));
    REQUIRE(file.get_row_total() == 0);
}

TEST_CASE("UnlockedFile does not open in a folder that does not exist") {
    TempDirectory directory("collector_unlocked_file_missing");
    UnlockedFile file;
    REQUIRE_FALSE(file.open(directory.get_path() / "missing" / "unlocked.csv"));
    REQUIRE_FALSE(file.append(makeRecord(1, sync_verdict::incomplete_set, std::chrono::microseconds(0), {0})));
}

TEST_CASE("UnlockedFile starts a new list when it is opened again") {
    TempDirectory directory("collector_unlocked_file_again");
    UnlockedFile file;
    REQUIRE(file.open(directory.get_path() / "first.csv"));
    REQUIRE(file.append(makeRecord(1, sync_verdict::incomplete_set, std::chrono::microseconds(0), {0})));
    REQUIRE(file.open(directory.get_path() / "second.csv"));
    REQUIRE(file.get_row_total() == 0);
    file.close();
    REQUIRE(readLines(directory.get_path() / "first.csv").size() == 2);
    REQUIRE(readLines(directory.get_path() / "second.csv").size() == 1);
}
