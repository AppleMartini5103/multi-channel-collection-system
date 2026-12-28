#pragma once

#include <cstdint>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "model/SensorSample.h"
#include "source/ISensorSource.h"
#include "storage/DiskGuard.h"

struct sensor_collector_config {
    std::chrono::milliseconds period{0};  // time between two readings
    uint64_t segmentSeconds = 0;          // length of one sensor file
    // asked before a sensor file is opened (design 4.23). empty: every file is opened
    std::shared_ptr<DiskGuard> diskGuard;
};

// where the readings of this run are stored. known once the pipeline has created its folder
struct sensor_session {
    std::filesystem::path directory;
    std::chrono::system_clock::time_point start;
};

// called from the sensor thread on every period until it returns a session
using sensor_session_provider_t = std::function<std::optional<sensor_session>()>;

struct sensor_collector_stats {
    uint64_t readTotal = 0;          // readings taken from the source
    uint64_t writtenTotal = 0;       // readings written to a file
    uint64_t writeFailureTotal = 0;  // readings that could not be written
    uint64_t unsavedTotal = 0;       // readings taken before the session folder existed
    bool sourceEnded = false;        // the source had nothing more to give
};

/**
 * @brief reads the sensors once per period and records the readings (assignment overview, 3.3)
 *
 * owns one thread: the source may block and the file certainly does (P2). the latest reading
 * is kept for the status report. readings taken before the session folder exists are kept as
 * the latest reading but not written; they are counted.
 *
 * start() and stop() belong to one controlling thread. the getters are safe from any thread
 */
class SensorCollector {
public:
    SensorCollector(const sensor_collector_config& config, std::unique_ptr<ISensorSource> source,
                    sensor_session_provider_t sessionProvider);
    ~SensorCollector();

    SensorCollector(const SensorCollector&) = delete;
    SensorCollector& operator=(const SensorCollector&) = delete;

    /**
     * @return false when the configuration is refused or the source cannot be opened
     */
    bool start();

    /**
     * @brief ends the thread and closes the file in progress
     */
    void stop();

    std::optional<sensor_sample> get_latest() const;
    sensor_collector_stats get_stats() const;

    /**
     * @return the names of the files finished so far, oldest first, at most MAX_REPORTED_FILES
     */
    std::vector<std::string> get_closed_files() const;

private:
    void run();
    bool waitUntil(std::chrono::steady_clock::time_point deadline);
    void recordClosed(const std::vector<std::string>& closed);

    sensor_collector_config _config;
    std::unique_ptr<ISensorSource> _source;
    sensor_session_provider_t _sessionProvider;

    mutable std::mutex _mutex;
    std::condition_variable _wake;
    bool _stopRequested;                    // guarded by _mutex
    std::optional<sensor_sample> _latest;   // guarded by _mutex
    sensor_collector_stats _stats;          // guarded by _mutex
    std::vector<std::string> _closedFiles;  // guarded by _mutex. bounded by MAX_REPORTED_FILES

    std::thread _thread;
};
