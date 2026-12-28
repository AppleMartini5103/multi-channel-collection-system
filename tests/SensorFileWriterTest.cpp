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

#include "storage/NativeSegmentFile.h"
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

// what the files of one writer are told to do. the calls are counted over every file it opens
struct failure_script {
    int openCalls = 0;
    int writeCalls = 0;
    int failOpenFrom = 0;   // the first open call that fails, counted from 1. 0: none
    int failOpenUntil = 0;  // the last one
    int failWriteFrom = 0;
    int failWriteUntil = 0;
    bool leavesHalf = false;  // a failed write puts the first half of the bytes into the file
};

bool isFailing(int call, int from, int until) {
    return from != 0 && call >= from && call <= until;
}

// a real file that refuses what the script says, the way a full disk does
class RefusingFile final : public ISegmentFile {
public:
    explicit RefusingFile(std::shared_ptr<failure_script> script)
        : _script(std::move(script)) {
    }

    bool open(const std::filesystem::path& path) override {
        _script->openCalls += 1;
        if (isFailing(_script->openCalls, _script->failOpenFrom, _script->failOpenUntil)) {
            return false;
        }
        return _file.open(path);
    }

    bool write(const std::vector<uint8_t>& bytes) override {
        _script->writeCalls += 1;
        if (!isFailing(_script->writeCalls, _script->failWriteFrom, _script->failWriteUntil)) {
            return _file.write(bytes);
        }
        if (_script->leavesHalf) {
            const std::vector<uint8_t> half(bytes.begin(),
                                            bytes.begin() + static_cast<std::ptrdiff_t>(bytes.size() / 2));
            _file.write(half);
        }
        return false;
    }

    bool truncate(uint64_t length) override {
        return _file.truncate(length);
    }

    bool sync() override {
        return _file.sync();
    }

    void close() override {
        _file.close();
    }

private:
    std::shared_ptr<failure_script> _script;
    NativeSegmentFile _file;
};

sensor_file_config makeRefusingConfig(const std::filesystem::path& directory,
                                      std::chrono::system_clock::time_point sessionStart,
                                      const std::shared_ptr<failure_script>& script) {
    sensor_file_config config = makeConfig(directory, sessionStart);
    config.fileFactory = [script]() -> std::unique_ptr<ISegmentFile> {
        return std::make_unique<RefusingFile>(script);
    };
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

TEST_CASE("SensorFileWriter counts a row the disk refused and leaves no half row in the file") {
    const TempDirectory directory("sensor_writer_refused_row");
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    const std::shared_ptr<failure_script> script = std::make_shared<failure_script>();
    // write call 1 is the header, 2 and 3 are rows, 4 is the row that fails
    script->failWriteFrom = 4;
    script->failWriteUntil = 4;
    script->leavesHalf = true;
    SensorFileWriter writer(makeRefusingConfig(directory.get_path(), start, script));
    std::vector<std::string> closed;
    const sensor_sample sample{1.0, 2.0, 3.0};

    CHECK(writer.write(sample, start, closed));
    CHECK(writer.write(sample, start, closed));
    CHECK_FALSE(writer.write(sample, start, closed));
    CHECK(writer.write(sample, start, closed));
    writer.close(closed);

    CHECK(writer.get_row_total() == 3);
    REQUIRE(closed.size() == 1);
    const std::vector<std::string> lines = readLines(directory.get_path() / closed[0]);
    REQUIRE(lines.size() == 4);
    CHECK(lines[0] == "no,time,temperature,humidity,acceleration");
    CHECK(lines[1].rfind("1,", 0) == 0);
    CHECK(lines[2].rfind("2,", 0) == 0);
    // the row after the refused one takes the next number: only written rows are counted
    CHECK(lines[3].rfind("3,", 0) == 0);
    CHECK(lines[3].size() == lines[2].size());
}

TEST_CASE("SensorFileWriter keeps reporting rows while the disk refuses them and writes again afterwards") {
    const TempDirectory directory("sensor_writer_refused_run");
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    const std::shared_ptr<failure_script> script = std::make_shared<failure_script>();
    script->failWriteFrom = 3;
    script->failWriteUntil = 7;
    SensorFileWriter writer(makeRefusingConfig(directory.get_path(), start, script));
    std::vector<std::string> closed;
    const sensor_sample sample{1.0, 2.0, 3.0};

    CHECK(writer.write(sample, start, closed));
    for (int row = 0; row < 5; row++) {
        CHECK_FALSE(writer.write(sample, start, closed));
    }
    CHECK(writer.write(sample, start, closed));
    writer.close(closed);

    CHECK(writer.get_row_total() == 2);
    REQUIRE(closed.size() == 1);
    CHECK(readLines(directory.get_path() / closed[0]).size() == 3);
}

TEST_CASE("SensorFileWriter removes a file whose header was refused and opens it again for the next row") {
    const TempDirectory directory("sensor_writer_refused_header");
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    const std::shared_ptr<failure_script> script = std::make_shared<failure_script>();
    script->failWriteFrom = 1;
    script->failWriteUntil = 1;
    script->leavesHalf = true;
    SensorFileWriter writer(makeRefusingConfig(directory.get_path(), start, script));
    std::vector<std::string> closed;
    const sensor_sample sample{1.0, 2.0, 3.0};

    CHECK_FALSE(writer.write(sample, start, closed));
    CHECK(std::filesystem::is_empty(directory.get_path()));
    CHECK(closed.empty());

    CHECK(writer.write(sample, start, closed));
    writer.close(closed);
    REQUIRE(closed.size() == 1);
    const std::vector<std::string> lines = readLines(directory.get_path() / closed[0]);
    REQUIRE(lines.size() == 2);
    CHECK(lines[0] == "no,time,temperature,humidity,acceleration");
    CHECK(lines[1].rfind("1,", 0) == 0);
}

TEST_CASE("SensorFileWriter reports every row while the file cannot be opened and recovers when it can") {
    const TempDirectory directory("sensor_writer_refused_open");
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    const std::shared_ptr<failure_script> script = std::make_shared<failure_script>();
    script->failOpenFrom = 1;
    script->failOpenUntil = 2;
    SensorFileWriter writer(makeRefusingConfig(directory.get_path(), start, script));
    std::vector<std::string> closed;
    const sensor_sample sample{1.0, 2.0, 3.0};

    CHECK_FALSE(writer.write(sample, start, closed));
    CHECK_FALSE(writer.write(sample, start, closed));
    CHECK(writer.write(sample, start, closed));
    writer.close(closed);

    CHECK(script->openCalls == 3);
    CHECK(writer.get_row_total() == 1);
    REQUIRE(closed.size() == 1);
    CHECK(readLines(directory.get_path() / closed[0]).size() == 2);
}

TEST_CASE("SensorFileWriter keeps the rows of a file when the next interval cannot be written") {
    const TempDirectory directory("sensor_writer_refused_interval");
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    const std::shared_ptr<failure_script> script = std::make_shared<failure_script>();
    // header and one row of the first file pass. everything of the second file is refused
    script->failWriteFrom = 3;
    script->failWriteUntil = 100;
    SensorFileWriter writer(makeRefusingConfig(directory.get_path(), start, script));
    std::vector<std::string> closed;
    const sensor_sample sample{1.0, 2.0, 3.0};

    CHECK(writer.write(sample, start, closed));
    CHECK_FALSE(writer.write(sample, start + std::chrono::seconds(60), closed));
    CHECK_FALSE(writer.write(sample, start + std::chrono::seconds(61), closed));
    writer.close(closed);

    // the second file never held a header, so it is neither left behind nor reported
    REQUIRE(closed.size() == 1);
    CHECK(readLines(directory.get_path() / closed[0]).size() == 2);
    size_t files = 0;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(directory.get_path())) {
        static_cast<void>(entry);
        files += 1;
    }
    CHECK(files == 1);
}

TEST_CASE("SensorFileWriter opens no new file once the disk guard refuses and keeps the file before it") {
    const TempDirectory directory("sensor_writer_guard_interval");
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    const std::shared_ptr<int> percent = std::make_shared<int>(40);
    const std::shared_ptr<int> calls = std::make_shared<int>(0);
    sensor_file_config config = makeConfig(directory.get_path(), start);
    config.diskGuard = std::make_shared<DiskGuard>(90, [percent, calls]() {
        *calls += 1;
        return std::optional<int>(*percent);
    });
    SensorFileWriter writer(config);
    std::vector<std::string> closed;
    const sensor_sample sample{1.0, 2.0, 3.0};

    CHECK(writer.write(sample, start, closed));
    *percent = 91;
    // the file in progress goes on: the disk is asked only when a file is opened
    CHECK(writer.write(sample, start + std::chrono::seconds(1), closed));
    CHECK(*calls == 1);

    CHECK_FALSE(writer.write(sample, start + std::chrono::seconds(60), closed));
    *percent = 5;
    CHECK_FALSE(writer.write(sample, start + std::chrono::seconds(61), closed));
    CHECK_FALSE(writer.write(sample, start + std::chrono::seconds(120), closed));
    CHECK(*calls == 2);
    writer.close(closed);

    CHECK(writer.get_row_total() == 2);
    REQUIRE(closed.size() == 1);
    CHECK(readLines(directory.get_path() / closed[0]).size() == 3);
    size_t files = 0;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(directory.get_path())) {
        static_cast<void>(entry);
        files += 1;
    }
    CHECK(files == 1);
}

TEST_CASE("SensorFileWriter writes nothing when the disk is at the limit from the start") {
    const TempDirectory directory("sensor_writer_guard_start");
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    sensor_file_config config = makeConfig(directory.get_path(), start);
    config.diskGuard = std::make_shared<DiskGuard>(90, []() {
        return std::optional<int>(90);
    });
    SensorFileWriter writer(config);
    std::vector<std::string> closed;
    const sensor_sample sample{1.0, 2.0, 3.0};

    CHECK_FALSE(writer.write(sample, start, closed));
    CHECK_FALSE(writer.write(sample, start, closed));
    writer.close(closed);
    CHECK(closed.empty());
    CHECK(writer.get_row_total() == 0);
    CHECK(std::filesystem::is_empty(directory.get_path()));
}
