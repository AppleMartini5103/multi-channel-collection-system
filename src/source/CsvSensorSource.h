#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

#include "source/ISensorSource.h"

struct csv_sensor_config {
    std::filesystem::path path;
    bool loop = false;  // start again from the first row at the end of the file
};

/**
 * @brief sensor readings replayed from a CSV file (assignment 3.1)
 *
 * one reading per row: no,time,temperature,humidity,acceleration. the time is read but not used
 * a row that does not parse is skipped, counted and logged. an over-long row is not trusted
 */
class CsvSensorSource : public ISensorSource {
public:
    explicit CsvSensorSource(csv_sensor_config config);
    ~CsvSensorSource() override;

    CsvSensorSource(const CsvSensorSource&) = delete;
    CsvSensorSource& operator=(const CsvSensorSource&) = delete;

    const char* get_name() const override;
    bool open() override;
    std::optional<sensor_sample> read() override;
    void close() override;

    uint64_t get_skipped_total() const;

    /**
     * @brief parse one row
     * @return false when the row is not a number, a time and three numbers. sample is left untouched
     */
    static bool parseRow(const std::string& row, sensor_sample& sample);

private:
    bool rewind();
    std::optional<sensor_sample> readUntilEnd();

    csv_sensor_config _config;
    std::ifstream _file;
    uint64_t _lineNumber;
    uint64_t _skippedTotal;
};
