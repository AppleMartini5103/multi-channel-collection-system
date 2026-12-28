#include <cstdint>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "sensor/SensorCollector.h"
#include "storage/DiskGuard.h"

namespace {

constexpr std::chrono::milliseconds TEST_PERIOD(20);
constexpr std::chrono::seconds WAIT_LIMIT(10);
constexpr std::chrono::milliseconds POLL_PERIOD(5);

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

// counts up: the n-th reading has the temperature n. ends after limit readings when limit is not 0
class CountingSensorSource : public ISensorSource {
public:
    CountingSensorSource(uint64_t limit, bool openable)
        : _limit(limit)
        , _openable(openable)
        , _count(0) {
    }

    const char* get_name() const override {
        return "counting_sensor";
    }

    bool open() override {
        return _openable;
    }

    std::optional<sensor_sample> read() override {
        if (_limit != 0 && _count >= _limit) {
            return std::nullopt;
        }
        _count += 1;
        sensor_sample sample;
        sample.temperature = static_cast<double>(_count);
        return sample;
    }

    void close() override {
    }

private:
    uint64_t _limit;
    bool _openable;
    uint64_t _count;
};

sensor_collector_config makeConfig() {
    sensor_collector_config config;
    config.period = TEST_PERIOD;
    config.segmentSeconds = 60;
    return config;
}

sensor_session_provider_t sessionIn(const std::filesystem::path& directory) {
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    return [directory, start]() {
        return std::optional<sensor_session>(sensor_session{directory, start});
    };
}

bool waitForRead(const SensorCollector& collector, uint64_t count) {
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + WAIT_LIMIT;
    while (collector.get_stats().readTotal < count) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(POLL_PERIOD);
    }
    return true;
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

TEST_CASE("SensorCollector refuses a configuration or a source it cannot use") {
    TempDirectory directory("collector_sensor_refuse");
    sensor_collector_config noPeriod = makeConfig();
    noPeriod.period = std::chrono::milliseconds(0);
    SensorCollector withoutPeriod(noPeriod, std::make_unique<CountingSensorSource>(0, true),
                                  sessionIn(directory.get_path()));
    REQUIRE_FALSE(withoutPeriod.start());

    SensorCollector withoutSource(makeConfig(), nullptr, sessionIn(directory.get_path()));
    REQUIRE_FALSE(withoutSource.start());

    SensorCollector withClosedSource(makeConfig(), std::make_unique<CountingSensorSource>(0, false),
                                     sessionIn(directory.get_path()));
    REQUIRE_FALSE(withClosedSource.start());
    REQUIRE_FALSE(withClosedSource.get_latest().has_value());
}

TEST_CASE("SensorCollector reads once per period, keeps the latest reading and records every one") {
    TempDirectory directory("collector_sensor_record");
    SensorCollector collector(makeConfig(), std::make_unique<CountingSensorSource>(0, true),
                              sessionIn(directory.get_path()));
    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    REQUIRE(collector.start());
    REQUIRE_FALSE(collector.start());
    REQUIRE(waitForRead(collector, 10));
    // the first reading is taken at once, so ten readings take nine periods
    REQUIRE(std::chrono::steady_clock::now() - started >= TEST_PERIOD * 9);
    REQUIRE(collector.get_latest().has_value());
    REQUIRE(collector.get_latest()->temperature >= 10.0);
    collector.stop();

    const sensor_collector_stats stats = collector.get_stats();
    REQUIRE(stats.writtenTotal == stats.readTotal);
    REQUIRE(stats.writeFailureTotal == 0);
    REQUIRE(stats.unsavedTotal == 0);
    REQUIRE_FALSE(stats.sourceEnded);

    // stopping finished the file: it is named with the session folder and holds a header and the rows
    const std::vector<std::string> closed = collector.get_closed_files();
    REQUIRE(closed.size() == 1);
    const std::string folder = directory.get_path().filename().string();
    REQUIRE(closed[0].rfind(folder + "/sensor_", 0) == 0);
    REQUIRE(countLines(directory.get_path() / closed[0].substr(folder.size() + 1)) == stats.readTotal + 1);
}

TEST_CASE("SensorCollector keeps reading before the session folder exists and writes once it does") {
    TempDirectory directory("collector_sensor_late");
    const std::shared_ptr<std::atomic<bool>> ready = std::make_shared<std::atomic<bool>>(false);
    const std::filesystem::path path = directory.get_path();
    const std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
    SensorCollector collector(makeConfig(), std::make_unique<CountingSensorSource>(0, true),
                              [ready, path, start]() -> std::optional<sensor_session> {
                                  if (!ready->load()) {
                                      return std::nullopt;
                                  }
                                  return sensor_session{path, start};
                              });
    REQUIRE(collector.start());
    REQUIRE(waitForRead(collector, 3));
    REQUIRE(collector.get_latest().has_value());
    REQUIRE(collector.get_stats().writtenTotal == 0);

    ready->store(true);
    const uint64_t readSoFar = collector.get_stats().readTotal;
    REQUIRE(waitForRead(collector, readSoFar + 3));
    collector.stop();

    const sensor_collector_stats stats = collector.get_stats();
    REQUIRE(stats.unsavedTotal >= 3);
    REQUIRE(stats.writtenTotal >= 3);
    REQUIRE(stats.unsavedTotal + stats.writtenTotal == stats.readTotal);
}

TEST_CASE("SensorCollector keeps the last reading when the source ends") {
    TempDirectory directory("collector_sensor_end");
    SensorCollector collector(makeConfig(), std::make_unique<CountingSensorSource>(4, true),
                              sessionIn(directory.get_path()));
    REQUIRE(collector.start());

    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + WAIT_LIMIT;
    while (!collector.get_stats().sourceEnded && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(POLL_PERIOD);
    }
    REQUIRE(collector.get_stats().sourceEnded);
    REQUIRE(collector.get_stats().readTotal == 4);
    REQUIRE(collector.get_latest()->temperature == 4.0);
    collector.stop();
    collector.stop();
    REQUIRE(collector.get_closed_files().size() == 1);
}

TEST_CASE("SensorCollector keeps reading and writes nothing while the disk guard refuses a file") {
    TempDirectory directory("collector_sensor_disk_guard");
    sensor_collector_config config = makeConfig();
    config.diskGuard = std::make_shared<DiskGuard>(90, []() {
        return std::optional<int>(90);
    });
    SensorCollector collector(config, std::make_unique<CountingSensorSource>(0, true), sessionIn(directory.get_path()));
    REQUIRE(collector.start());
    REQUIRE(waitForRead(collector, 10));
    // the status keeps the latest reading: only the storing stopped
    REQUIRE(collector.get_latest().has_value());
    collector.stop();

    const sensor_collector_stats stats = collector.get_stats();
    REQUIRE(stats.readTotal >= 10);
    REQUIRE(stats.writtenTotal == 0);
    REQUIRE(stats.writeFailureTotal == stats.readTotal);
    REQUIRE(collector.get_closed_files().empty());
    REQUIRE(std::filesystem::is_empty(directory.get_path()));
}
