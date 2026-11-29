#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "storage/SensorFileWriter.h"
#include "util/time/TimeText.h"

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
    std::vector<std::string> lines;
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line)) {
        lines.push_back(line);
    }
    return lines;
}

sensor_file_config makeConfig(const std::filesystem::path& directory,
                              std::chrono::system_clock::time_point sessionStart) {
    sensor_file_config config;
    config.directory = directory;
    config.sessionStart = sessionStart;
    config.segmentSeconds = 60;
    return config;
}

}  // namespace

TEST_CASE("SensorFileWriter writes number, time and the values with two decimals") {
    TempDirectory directory("collector_sensor_file_rows");
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    std::vector<std::string> closed;
    {
        SensorFileWriter writer(makeConfig(directory.get_path(), start));
        REQUIRE(writer.write(sensor_sample{24.512, 60.2, 0.034}, start + std::chrono::milliseconds(100), closed));
        REQUIRE(writer.write(sensor_sample{-40.0, 100.0, -19.6}, start + std::chrono::milliseconds(200), closed));
        REQUIRE(closed.empty());
        REQUIRE(writer.get_row_total() == 2);
        writer.close(closed);
    }
    REQUIRE(closed.size() == 1);
    REQUIRE(closed[0] == "sensor_" + formatFileTime(start) + ".csv");

    const std::vector<std::string> lines = readLines(directory.get_path() / closed[0]);
    REQUIRE(lines.size() == 3);
    REQUIRE(lines[0] == "no,time,temperature,humidity,acceleration");
    REQUIRE(lines[1] == "1," + formatMilliTime(start + std::chrono::milliseconds(100)) + ",24.51,60.20,0.03");
    REQUIRE(lines[2] == "2," + formatMilliTime(start + std::chrono::milliseconds(200)) + ",-40.00,100.00,-19.60");
}

TEST_CASE("SensorFileWriter begins a new file per interval and numbers the rows on through the session") {
    TempDirectory directory("collector_sensor_file_segments");
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    std::vector<std::string> closed;
    SensorFileWriter writer(makeConfig(directory.get_path(), start));

    REQUIRE(writer.write(sensor_sample{1.0, 2.0, 3.0}, start + std::chrono::seconds(59), closed));
    REQUIRE(closed.empty());
    // the boundary is counted from the session start, like the one of the video files
    REQUIRE(writer.write(sensor_sample{4.0, 5.0, 6.0}, start + std::chrono::seconds(60), closed));
    REQUIRE(closed.size() == 1);
    REQUIRE(writer.write(sensor_sample{7.0, 8.0, 9.0}, start + std::chrono::seconds(185), closed));
    REQUIRE(closed.size() == 2);
    writer.close(closed);
    REQUIRE(closed.size() == 3);

    REQUIRE(closed[0] == "sensor_" + formatFileTime(start) + ".csv");
    REQUIRE(closed[1] == "sensor_" + formatFileTime(start + std::chrono::seconds(60)) + ".csv");
    // an interval without a reading leaves no file: the name follows the interval, not the count
    REQUIRE(closed[2] == "sensor_" + formatFileTime(start + std::chrono::seconds(180)) + ".csv");

    const std::vector<std::string> second = readLines(directory.get_path() / closed[1]);
    REQUIRE(second.size() == 2);
    REQUIRE(second[0] == "no,time,temperature,humidity,acceleration");
    REQUIRE(second[1].rfind("2,", 0) == 0);
    const std::vector<std::string> third = readLines(directory.get_path() / closed[2]);
    REQUIRE(third[1].rfind("3,", 0) == 0);
}

TEST_CASE("SensorFileWriter puts a reading from before the session start into the first file") {
    TempDirectory directory("collector_sensor_file_early");
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    std::vector<std::string> closed;
    SensorFileWriter writer(makeConfig(directory.get_path(), start));
    REQUIRE(writer.write(sensor_sample{1.0, 2.0, 3.0}, start - std::chrono::milliseconds(150), closed));
    writer.close(closed);
    REQUIRE(closed.size() == 1);
    REQUIRE(closed[0] == "sensor_" + formatFileTime(start) + ".csv");
}

TEST_CASE("SensorFileWriter reports a folder it cannot write into") {
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    std::vector<std::string> closed;
    SensorFileWriter missing(
        makeConfig(std::filesystem::temp_directory_path() / "collector_no_such_folder" / "deeper", start));
    REQUIRE_FALSE(missing.write(sensor_sample{1.0, 2.0, 3.0}, start, closed));
    REQUIRE(missing.get_row_total() == 0);

    TempDirectory directory("collector_sensor_file_zero");
    sensor_file_config zero = makeConfig(directory.get_path(), start);
    zero.segmentSeconds = 0;
    SensorFileWriter withoutInterval(zero);
    REQUIRE_FALSE(withoutInterval.write(sensor_sample{1.0, 2.0, 3.0}, start, closed));
}
