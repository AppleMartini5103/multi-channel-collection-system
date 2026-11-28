#include <cstddef>

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include <catch2/catch_test_macros.hpp>

#include "storage/IndexFile.h"

namespace {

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

TEST_CASE("IndexFile writes a header and one row per finished segment") {
    TempDirectory directory("collector_index_file");
    const std::filesystem::path path = directory.get_path() / "index.csv";
    IndexFile index;
    REQUIRE(index.open(path));

    segment_record record;
    record.segment = 3;
    record.channel = 1;
    record.fileName = "ch1_20261128_143000.h264";
    record.firstTick = 90;
    record.lastTick = 119;
    record.packetCount = 30;
    record.byteCount = 4096;
    record.startsWithKeyframe = true;
    REQUIRE(index.append(record));
    REQUIRE(index.append(record));
    index.close();

    REQUIRE(index.get_row_total() == 2);
    REQUIRE(countLines(path) == 3);

    std::ifstream file(path);
    std::string header;
    std::string row;
    std::getline(file, header);
    std::getline(file, row);
    REQUIRE(header == "segment,channel,file,first_tick,last_tick,packets,bytes,cut_mode,starts_with_keyframe");
    REQUIRE(row == "3,1,ch1_20261128_143000.h264,90,119,30,4096,force_keyframe,1");
}

TEST_CASE("IndexFile refuses a row before it is opened") {
    IndexFile index;
    REQUIRE_FALSE(index.append(segment_record{}));
}
