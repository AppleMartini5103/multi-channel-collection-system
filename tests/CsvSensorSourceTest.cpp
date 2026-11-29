#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>

#include <catch2/catch_test_macros.hpp>

#include "source/CsvSensorSource.h"

namespace {

// writes the text to a file in the temp directory and removes it at the end of the test
class TempCsvFile {
public:
    TempCsvFile(const std::string& name, const std::string& text)
        : _path(std::filesystem::temp_directory_path() / name) {
        std::ofstream file(_path, std::ios::binary | std::ios::trunc);
        file << text;
    }

    ~TempCsvFile() {
        std::error_code ignored;
        std::filesystem::remove(_path, ignored);
    }

    TempCsvFile(const TempCsvFile&) = delete;
    TempCsvFile& operator=(const TempCsvFile&) = delete;

    const std::filesystem::path& get_path() const {
        return _path;
    }

private:
    std::filesystem::path _path;
};

}  // namespace

TEST_CASE("CsvSensorSource parses a row of number, time and three values") {
    sensor_sample sample;
    REQUIRE(CsvSensorSource::parseRow("1, 2026-11-29 21:00:00.100 ,24.5, 60.2 ,0.03", sample));
    REQUIRE(sample.temperature == 24.5);
    REQUIRE(sample.humidity == 60.2);
    REQUIRE(sample.acceleration == 0.03);
}

TEST_CASE("CsvSensorSource rejects a bad row and leaves the output alone") {
    sensor_sample sample;
    sample.temperature = 1.0;
    // the old three column form, too few and too many columns
    REQUIRE_FALSE(CsvSensorSource::parseRow("24.5,60.2,0.03", sample));
    REQUIRE_FALSE(CsvSensorSource::parseRow("1,2026-11-29 21:00:00.100,24.5,60.2", sample));
    REQUIRE_FALSE(CsvSensorSource::parseRow("1,2026-11-29 21:00:00.100,24.5,60.2,0.03,9", sample));
    // a row number that is not a number, a missing or an over-long time
    REQUIRE_FALSE(CsvSensorSource::parseRow("-1,2026-11-29 21:00:00.100,24.5,60.2,0.03", sample));
    REQUIRE_FALSE(CsvSensorSource::parseRow("1.5,2026-11-29 21:00:00.100,24.5,60.2,0.03", sample));
    REQUIRE_FALSE(CsvSensorSource::parseRow("1,,24.5,60.2,0.03", sample));
    REQUIRE_FALSE(CsvSensorSource::parseRow("1," + std::string(33, '2') + ",24.5,60.2,0.03", sample));
    // values that are not numbers
    REQUIRE_FALSE(CsvSensorSource::parseRow("1,2026-11-29 21:00:00.100,24.5,abc,0.03", sample));
    REQUIRE_FALSE(CsvSensorSource::parseRow("1,2026-11-29 21:00:00.100,24.5,,0.03", sample));
    REQUIRE_FALSE(CsvSensorSource::parseRow("1,2026-11-29 21:00:00.100,24.5x,60.2,0.03", sample));
    REQUIRE_FALSE(CsvSensorSource::parseRow("1,t,2," + std::string(300, '3') + ",4", sample));
    REQUIRE(sample.temperature == 1.0);
}

TEST_CASE("CsvSensorSource fails to open a file that does not exist") {
    CsvSensorSource source({std::filesystem::temp_directory_path() / "collector_no_such_file.csv", false});
    REQUIRE_FALSE(source.open());
    REQUIRE_FALSE(source.read().has_value());
}

TEST_CASE("CsvSensorSource skips the header, comments and bad rows and counts the bad ones") {
    const TempCsvFile file("collector_sensor_mixed.csv", "no,time,temperature,humidity,acceleration\r\n"
                                                         "# comment\n"
                                                         "1,2026-11-29 21:00:00.000,20.0,50.0,0.01\n"
                                                         "broken row\n"
                                                         "\n"
                                                         "2,2026-11-29 21:00:00.100,21.5,51.0,0.02\n"
                                                         "3,2026-11-29 21:00:00.200,22.0,52.0\n");
    CsvSensorSource source({file.get_path(), false});
    REQUIRE(source.open());

    const std::optional<sensor_sample> first = source.read();
    REQUIRE(first.has_value());
    REQUIRE(first->temperature == 20.0);

    const std::optional<sensor_sample> second = source.read();
    REQUIRE(second.has_value());
    REQUIRE(second->humidity == 51.0);

    REQUIRE_FALSE(source.read().has_value());
    // "broken row" starts with a letter and is taken as a header. only the short row is counted
    REQUIRE(source.get_skipped_total() == 1);
}

TEST_CASE("CsvSensorSource starts again from the first row in loop mode") {
    const TempCsvFile file("collector_sensor_loop.csv", "1,t0,1,2,3\n2,t1,4,5,6\n");
    CsvSensorSource source({file.get_path(), true});
    REQUIRE(source.open());

    REQUIRE(source.read()->temperature == 1.0);
    REQUIRE(source.read()->temperature == 4.0);
    REQUIRE(source.read()->temperature == 1.0);
}

TEST_CASE("CsvSensorSource ends instead of spinning when a looped file has no valid row") {
    const TempCsvFile file("collector_sensor_empty.csv", "no,time,temperature,humidity,acceleration\n");
    CsvSensorSource source({file.get_path(), true});
    REQUIRE(source.open());
    REQUIRE_FALSE(source.read().has_value());
}
