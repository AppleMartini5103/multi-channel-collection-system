#include "source/CsvSensorSource.h"

#include <array>
#include <charconv>
#include <string_view>
#include <system_error>
#include <utility>

#include "util/log/Logger.h"

namespace {

// no,time,temperature,humidity,acceleration (user decision 2026-11-28, 2026-11-29)
constexpr size_t CSV_COLUMN_COUNT = 5;
constexpr size_t CSV_VALUE_COUNT = 3;
constexpr size_t CSV_MAX_TIME_LENGTH = 32;
// a sensor row is a number, a time and three short numbers. anything longer is not a row of this format
constexpr size_t CSV_MAX_ROW_LENGTH = 256;
constexpr char CSV_SEPARATOR = ',';
constexpr char CSV_COMMENT = '#';

std::string_view trim(std::string_view text) {
    constexpr std::string_view BLANK = " \t\r\n";
    const size_t first = text.find_first_not_of(BLANK);
    if (first == std::string_view::npos) {
        return {};
    }
    const size_t last = text.find_last_not_of(BLANK);
    return text.substr(first, last - first + 1);
}

bool parseNumber(std::string_view text, double& value) {
    const std::string_view trimmed = trim(text);
    if (trimmed.empty()) {
        return false;
    }
    double parsed = 0.0;
    const char* begin = trimmed.data();
    const char* end = trimmed.data() + trimmed.size();
    const std::from_chars_result result = std::from_chars(begin, end, parsed);
    if (result.ec != std::errc() || result.ptr != end) {
        return false;
    }
    value = parsed;
    return true;
}

bool parseCount(std::string_view text) {
    const std::string_view trimmed = trim(text);
    if (trimmed.empty()) {
        return false;
    }
    uint64_t parsed = 0;
    const char* begin = trimmed.data();
    const char* end = trimmed.data() + trimmed.size();
    const std::from_chars_result result = std::from_chars(begin, end, parsed);
    return result.ec == std::errc() && result.ptr == end;
}

bool isHeaderOrBlank(std::string_view row) {
    const std::string_view trimmed = trim(row);
    if (trimmed.empty() || trimmed.front() == CSV_COMMENT) {
        return true;
    }
    // a header row starts with a letter, a data row with a digit, sign or dot
    const char first = trimmed.front();
    return (first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z');
}

}  // namespace

CsvSensorSource::CsvSensorSource(csv_sensor_config config)
    : _config(std::move(config))
    , _lineNumber(0)
    , _skippedTotal(0) {
}

CsvSensorSource::~CsvSensorSource() {
    try {
        if (_file.is_open()) {
            _file.close();
        }
    } catch (...) {
        reportDestructorFailure("CsvSensorSource");
    }
}

const char* CsvSensorSource::get_name() const {
    return "csv_sensor";
}

bool CsvSensorSource::open() {
    close();
    _file.open(_config.path);
    if (!_file.is_open()) {
        LOG_ERROR(sensor, cfg, "open failed reason=cannot_open path={}", _config.path.string());
        return false;
    }
    _lineNumber = 0;
    LOG_INFO(sensor, life, "opened source={} path={} loop={}", get_name(), _config.path.string(), _config.loop);
    return true;
}

std::optional<sensor_sample> CsvSensorSource::read() {
    if (!_file.is_open()) {
        return std::nullopt;
    }
    std::optional<sensor_sample> sample = readUntilEnd();
    if (sample || !_config.loop) {
        return sample;
    }
    // end of file in loop mode: one more pass. a file with no valid row still ends here
    if (!rewind()) {
        return std::nullopt;
    }
    return readUntilEnd();
}

void CsvSensorSource::close() {
    if (_file.is_open()) {
        _file.close();
    }
    _file.clear();
}

uint64_t CsvSensorSource::get_skipped_total() const {
    return _skippedTotal;
}

bool CsvSensorSource::parseRow(const std::string& row, sensor_sample& sample) {
    if (row.size() > CSV_MAX_ROW_LENGTH) {
        return false;
    }
    std::array<std::string_view, CSV_COLUMN_COUNT> fields{};
    std::string_view rest(row);
    for (size_t column = 0; column < CSV_COLUMN_COUNT; ++column) {
        const bool isLast = column + 1 == CSV_COLUMN_COUNT;
        const size_t separator = rest.find(CSV_SEPARATOR);
        if (isLast != (separator == std::string_view::npos)) {
            return false;  // too few or too many columns
        }
        fields[column] = isLast ? rest : rest.substr(0, separator);
        if (!isLast) {
            rest.remove_prefix(separator + 1);
        }
    }
    // the row number has to be a number. the time is read but not used: the replay follows the
    // read period of the collector, not the times in the file (user decision 2026-11-29)
    const std::string_view time = trim(fields[1]);
    if (!parseCount(fields[0]) || time.empty() || time.size() > CSV_MAX_TIME_LENGTH) {
        return false;
    }
    std::array<double, CSV_VALUE_COUNT> values{};
    for (size_t index = 0; index < CSV_VALUE_COUNT; ++index) {
        if (!parseNumber(fields[index + 2], values[index])) {
            return false;
        }
    }
    sample.temperature = values[0];
    sample.humidity = values[1];
    sample.acceleration = values[2];
    return true;
}

bool CsvSensorSource::rewind() {
    _file.clear();
    _file.seekg(0, std::ios::beg);
    _lineNumber = 0;
    return _file.good();
}

std::optional<sensor_sample> CsvSensorSource::readUntilEnd() {
    std::string row;
    while (std::getline(_file, row)) {
        _lineNumber += 1;
        if (isHeaderOrBlank(row)) {
            continue;
        }
        sensor_sample sample;
        if (parseRow(row, sample)) {
            return sample;
        }
        _skippedTotal += 1;
        LOG_WARN(sensor, prot, "dropped reason=bad_row line={} length={} skipped_total={}", _lineNumber, row.size(),
                 _skippedTotal);
    }
    return std::nullopt;
}
