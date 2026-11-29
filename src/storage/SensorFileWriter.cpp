#include "storage/SensorFileWriter.h"

#include <cstdio>

#include <array>

#include "util/log/Logger.h"
#include "util/time/TimeText.h"

namespace {

constexpr const char* CSV_HEADER = "no,time,temperature,humidity,acceleration\n";
// longest row: a 20 digit number, a 23 character time and three values of up to 24 characters
constexpr size_t ROW_CAPACITY = 128;

}  // namespace

SensorFileWriter::SensorFileWriter(const sensor_file_config& config)
    : _config(config)
    , _segment(0)
    , _rowTotal(0)
    , _isOpen(false) {
}

SensorFileWriter::~SensorFileWriter() {
    try {
        if (_isOpen) {
            _file.close();
        }
    } catch (...) {
        reportDestructorFailure("SensorFileWriter");
    }
}

bool SensorFileWriter::write(const sensor_sample& sample, std::chrono::system_clock::time_point time,
                             std::vector<std::string>& closed) {
    if (_config.segmentSeconds == 0) {
        return false;
    }
    // a reading stamped before the session start belongs to the first file
    const std::chrono::seconds elapsed = std::chrono::duration_cast<std::chrono::seconds>(time - _config.sessionStart);
    const uint64_t segment = elapsed.count() > 0 ? static_cast<uint64_t>(elapsed.count()) / _config.segmentSeconds : 0;
    if (_isOpen && segment != _segment) {
        close(closed);
    }
    if (!_isOpen && !openSegment(segment)) {
        return false;
    }

    std::array<char, ROW_CAPACITY> row{};
    const int length = std::snprintf(row.data(), row.size(), "%llu,%s,%.2f,%.2f,%.2f\n",
                                     static_cast<unsigned long long>(_rowTotal + 1), formatMilliTime(time).c_str(),
                                     sample.temperature, sample.humidity, sample.acceleration);
    if (length <= 0 || static_cast<size_t>(length) >= row.size()) {
        LOG_ERROR(store, sys, "sensor row not written reason=row_too_long file={}", _fileName);
        return false;
    }
    _file.write(row.data(), length);
    if (!_file.good()) {
        LOG_ERROR(store, sys, "sensor row not written reason=write_failed file={}", _fileName);
        return false;
    }
    _rowTotal += 1;
    return true;
}

void SensorFileWriter::close(std::vector<std::string>& closed) {
    if (!_isOpen) {
        return;
    }
    _file.close();
    _isOpen = false;
    closed.push_back(_fileName);
}

uint64_t SensorFileWriter::get_row_total() const {
    return _rowTotal;
}

bool SensorFileWriter::openSegment(uint64_t segment) {
    const std::chrono::seconds offset(static_cast<int64_t>(segment * _config.segmentSeconds));
    _fileName = "sensor_" + formatFileTime(_config.sessionStart + offset) + ".csv";
    _file.open(_config.directory / _fileName, std::ios::binary | std::ios::trunc);
    if (!_file.is_open()) {
        LOG_ERROR(store, sys, "open failed file={}", _fileName);
        return false;
    }
    _file << CSV_HEADER;
    _segment = segment;
    _isOpen = true;
    return true;
}
