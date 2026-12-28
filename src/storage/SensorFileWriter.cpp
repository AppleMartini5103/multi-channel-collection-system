#include "storage/SensorFileWriter.h"

#include <cstdio>

#include <array>
#include <string_view>
#include <system_error>

#include "storage/NativeSegmentFile.h"
#include "util/log/Logger.h"
#include "util/time/TimeText.h"

namespace {

constexpr std::string_view CSV_HEADER = "no,time,temperature,humidity,acceleration\n";
// longest row: a 20 digit number, a 23 character time and three values of up to 24 characters
constexpr size_t ROW_CAPACITY = 128;

// logged when the guard stopped without a usage of its own to show
constexpr int UNKNOWN_PERCENT = -1;

}  // namespace

SensorFileWriter::SensorFileWriter(const sensor_file_config& config)
    : _config(config)
    , _segment(0)
    , _rowTotal(0)
    , _fileBytes(0)
    , _lostRows(0)
    , _isOpen(false)
    , _isFailing(false)
    , _isGuardStopped(false) {
}

SensorFileWriter::~SensorFileWriter() {
    try {
        if (_isOpen && _file) {
            _file->close();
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
    if (!_isOpen) {
        if (_isGuardStopped) {
            return false;
        }
        if (_config.diskGuard && !_config.diskGuard->allowsNewFile()) {
            // design 4.23: the disk is at its limit. the rows are counted by the caller
            LOG_ERROR(store, sys, "sensor storing stopped reason=disk_usage usage_percent={} limit_percent={}",
                      _config.diskGuard->get_last_usage_percent().value_or(UNKNOWN_PERCENT),
                      _config.diskGuard->get_stop_percent());
            _isGuardStopped = true;
            return false;
        }
        if (!openSegment(segment)) {
            return false;
        }
    }

    std::array<char, ROW_CAPACITY> row{};
    const int length = std::snprintf(row.data(), row.size(), "%llu,%s,%.2f,%.2f,%.2f\n",
                                     static_cast<unsigned long long>(_rowTotal + 1), formatMilliTime(time).c_str(),
                                     sample.temperature, sample.humidity, sample.acceleration);
    if (length <= 0 || static_cast<size_t>(length) >= row.size()) {
        LOG_ERROR(store, sys, "sensor row not written reason=row_too_long file={}", _fileName);
        return false;
    }
    if (!writeText(row.data(), static_cast<size_t>(length))) {
        // the file may hold a part of the row: it is cut back to the last whole one
        if (!_file->truncate(_fileBytes)) {
            LOG_ERROR(store, sys, "sensor file not cut back file={} length={}", _fileName, _fileBytes);
        }
        noteFailure("write_failed");
        return false;
    }
    _fileBytes += static_cast<uint64_t>(length);
    _rowTotal += 1;
    noteSuccess();
    return true;
}

void SensorFileWriter::close(std::vector<std::string>& closed) {
    if (!_isOpen) {
        return;
    }
    _file->close();
    _isOpen = false;
    closed.push_back(_fileName);
}

uint64_t SensorFileWriter::get_row_total() const {
    return _rowTotal;
}

bool SensorFileWriter::openSegment(uint64_t segment) {
    const std::chrono::seconds offset(static_cast<int64_t>(segment * _config.segmentSeconds));
    _fileName = "sensor_" + formatFileTime(_config.sessionStart + offset) + ".csv";
    const std::filesystem::path path = _config.directory / _fileName;
    if (!_file) {
        _file = _config.fileFactory ? _config.fileFactory() : std::make_unique<NativeSegmentFile>();
    }
    if (!_file || !_file->open(path)) {
        noteFailure("open_failed");
        return false;
    }
    if (!writeText(CSV_HEADER.data(), CSV_HEADER.size())) {
        // a file without its header is of no use to a reader: it is not left behind
        _file->close();
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        noteFailure("header_not_written");
        return false;
    }
    _fileBytes = CSV_HEADER.size();
    _segment = segment;
    _isOpen = true;
    return true;
}

bool SensorFileWriter::writeText(const char* text, size_t length) {
    const std::vector<uint8_t> bytes(text, text + length);
    return _file->write(bytes);
}

void SensorFileWriter::noteFailure(const char* reason) {
    _lostRows += 1;
    if (!_isFailing) {
        _isFailing = true;
        LOG_ERROR(store, sys, "sensor storing stopped reason={} file={}", reason, _fileName);
    }
}

void SensorFileWriter::noteSuccess() {
    if (_isFailing) {
        LOG_INFO(store, life, "sensor storing resumed file={} lost_rows={}", _fileName, _lostRows);
    }
    _isFailing = false;
    _lostRows = 0;
}
