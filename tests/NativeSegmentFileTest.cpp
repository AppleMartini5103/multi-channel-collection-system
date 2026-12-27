#include <cstdint>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "storage/NativeSegmentFile.h"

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

std::vector<uint8_t> readAll(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

}  // namespace

TEST_CASE("NativeSegmentFile writes the bytes it is given in order") {
    TempDirectory directory("collector_native_file_write");
    const std::filesystem::path path = directory.get_path() / "a.bin";
    NativeSegmentFile file;

    REQUIRE(file.open(path));
    REQUIRE(file.write({1, 2, 3}));
    REQUIRE(file.write({4, 5}));
    file.close();

    REQUIRE(readAll(path) == std::vector<uint8_t>{1, 2, 3, 4, 5});
}

TEST_CASE("NativeSegmentFile cuts the file and goes on writing from the cut") {
    TempDirectory directory("collector_native_file_truncate");
    const std::filesystem::path path = directory.get_path() / "a.bin";
    NativeSegmentFile file;

    REQUIRE(file.open(path));
    REQUIRE(file.write({1, 2, 3, 4, 5}));
    REQUIRE(file.truncate(2));
    REQUIRE(file.write({9}));
    file.close();

    REQUIRE(readAll(path) == std::vector<uint8_t>{1, 2, 9});
}

TEST_CASE("NativeSegmentFile replaces a file of the same name") {
    TempDirectory directory("collector_native_file_replace");
    const std::filesystem::path path = directory.get_path() / "a.bin";
    NativeSegmentFile file;

    REQUIRE(file.open(path));
    REQUIRE(file.write({1, 2, 3}));
    file.close();
    REQUIRE(file.open(path));
    REQUIRE(file.write({7}));
    file.close();

    REQUIRE(readAll(path) == std::vector<uint8_t>{7});
}

TEST_CASE("NativeSegmentFile refuses every call while it is not open") {
    TempDirectory directory("collector_native_file_closed");
    NativeSegmentFile file;

    REQUIRE_FALSE(file.write({1}));
    REQUIRE_FALSE(file.truncate(0));
    file.close();  // closing twice or before opening does nothing

    REQUIRE_FALSE(file.open(directory.get_path() / "missing" / "a.bin"));
    REQUIRE_FALSE(file.write({1}));

    REQUIRE(file.open(directory.get_path() / "a.bin"));
    file.close();
    file.close();
    REQUIRE_FALSE(file.write({1}));
}

TEST_CASE("NativeSegmentFile writes nothing for an empty buffer and reports success") {
    TempDirectory directory("collector_native_file_empty");
    const std::filesystem::path path = directory.get_path() / "a.bin";
    NativeSegmentFile file;

    REQUIRE(file.open(path));
    REQUIRE(file.write({}));
    file.close();
    REQUIRE(std::filesystem::file_size(path) == 0);
}

TEST_CASE("NativeSegmentFile hands an open file to the disk and refuses a closed one") {
    TempDirectory directory("collector_native_file_sync");
    const std::filesystem::path path = directory.get_path() / "a.bin";
    NativeSegmentFile file;

    REQUIRE_FALSE(file.sync());
    REQUIRE(file.open(path));
    REQUIRE(file.sync());  // an empty file
    REQUIRE(file.write({1, 2, 3}));
    REQUIRE(file.sync());
    REQUIRE(file.sync());  // twice in a row
    REQUIRE(file.write({4}));
    file.close();
    REQUIRE_FALSE(file.sync());

    REQUIRE(readAll(path) == std::vector<uint8_t>{1, 2, 3, 4});
}
