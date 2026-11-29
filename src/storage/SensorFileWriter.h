#pragma once

#include <cstdint>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "model/SensorSample.h"

struct sensor_file_config {
    std::filesystem::path directory;                     // the session folder the video files go to
    std::chrono::system_clock::time_point sessionStart;  // wall clock time of capture tick 0
    uint64_t segmentSeconds = 0;                         // length of one file, the same as for the video
};

/**
 * @brief writes the sensor readings into a new CSV file per interval (assignment 3.3)
 *
 * file name: sensor_YYYYMMDD_HHMMSS.csv, the local time the interval begins.
 * columns: no,time,temperature,humidity,acceleration. no counts on through the session, the
 * time is local to the millisecond, the values have two decimals (user decisions 2026-11-28,
 * 2026-11-29). the interval boundaries are those of the video files: counted from the session
 * start, not from the first reading.
 *
 * file I/O blocks: use from the sensor thread only
 */
class SensorFileWriter {
public:
    explicit SensorFileWriter(const sensor_file_config& config);
    ~SensorFileWriter();

    SensorFileWriter(const SensorFileWriter&) = delete;
    SensorFileWriter& operator=(const SensorFileWriter&) = delete;

    /**
     * @param closed the name of every file this call finished is appended
     * @return false when the reading could not be written. the reason is logged
     */
    bool write(const sensor_sample& sample, std::chrono::system_clock::time_point time,
               std::vector<std::string>& closed);

    /**
     * @brief finishes the file in progress
     */
    void close(std::vector<std::string>& closed);

    uint64_t get_row_total() const;

private:
    bool openSegment(uint64_t segment);

    sensor_file_config _config;
    std::ofstream _file;
    std::string _fileName;
    uint64_t _segment;
    uint64_t _rowTotal;
    bool _isOpen;
};
