#pragma once

#include <cstddef>
#include <cstdint>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "model/SensorSample.h"
#include "storage/DiskGuard.h"
#include "storage/ISegmentFile.h"

struct sensor_file_config {
    std::filesystem::path directory;                     // the session folder the video files go to
    std::chrono::system_clock::time_point sessionStart;  // wall clock time of capture tick 0
    uint64_t segmentSeconds = 0;                         // length of one file, the same as for the video
    segment_file_factory_t fileFactory;                  // empty: the files of the operating system
    std::shared_ptr<DiskGuard> diskGuard;                // asked before a file is opened. empty: every file is opened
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
 * a row is handed to the operating system by the call that writes it, with no buffer in between,
 * so a write the disk refuses is seen by that call. the refused row is cut from the file again,
 * counted by the caller and logged once for a run of failures (design document 4.16).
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
    bool writeText(const char* text, size_t length);
    void noteFailure(const char* reason);
    void noteSuccess();

    sensor_file_config _config;
    std::unique_ptr<ISegmentFile> _file;
    std::string _fileName;
    uint64_t _segment;
    uint64_t _rowTotal;
    uint64_t _fileBytes;  // length of the file up to the last row that was written whole
    uint64_t _lostRows;   // rows refused since the last one that was written
    bool _isOpen;
    bool _isFailing;       // a run of failures is going on and was logged
    bool _isGuardStopped;  // the disk guard refused a file: nothing is written until a new session
};
