#include "storage/UnlockedFile.h"

#include <sstream>
#include <vector>

#include "util/log/Logger.h"

namespace {

// the names the verdict column holds. chosen by the implementation
const char* toText(sync_verdict verdict) {
    switch (verdict) {
        case sync_verdict::locked:
            return "locked";
        case sync_verdict::offset_exceeded:
            return "offset_exceeded";
        case sync_verdict::incomplete_set:
            return "incomplete_set";
        case sync_verdict::tick_mismatch:
            return "tick_mismatch";
        default:
            return "unknown";
    }
}

// between the channel numbers of one row. a comma would split the column
constexpr char CHANNEL_SEPARATOR = ';';

}  // namespace

UnlockedFile::UnlockedFile()
    : _isOpen(false)
    , _rowTotal(0) {
}

bool UnlockedFile::writeLine(const std::string& line) {
    return _file.write(std::vector<uint8_t>(line.begin(), line.end()));
}

bool UnlockedFile::open(const std::filesystem::path& path) {
    close();
    _rowTotal = 0;
    if (!_file.open(path)) {
        LOG_ERROR(store, sys, "unlocked list open failed path={}", path.string());
        return false;
    }
    _isOpen = true;
    // user decision 2026-12-27
    return writeLine("tick,verdict,max_offset_us,stored_channels\n");
}

bool UnlockedFile::append(const unlocked_set_record& record) {
    if (!_isOpen) {
        return false;
    }
    std::ostringstream line;
    line << record.tick << ',' << toText(record.verdict) << ','
         << std::chrono::duration_cast<std::chrono::microseconds>(record.maxOffset).count() << ',';
    for (size_t index = 0; index < record.storedChannels.size(); ++index) {
        if (index > 0) {
            line << CHANNEL_SEPARATOR;
        }
        line << record.storedChannels[index];
    }
    line << '\n';
    if (!writeLine(line.str())) {
        LOG_ERROR(store, sys, "unlocked list write failed tick={}", record.tick);
        return false;
    }
    _rowTotal += 1;
    return true;
}

bool UnlockedFile::sync() {
    return _isOpen && _file.sync();
}

void UnlockedFile::close() {
    if (_isOpen) {
        if (!_file.sync()) {
            LOG_ERROR(store, sys, "unlocked list sync failed rows={}", _rowTotal);
        }
        _file.close();
        _isOpen = false;
    }
}

uint64_t UnlockedFile::get_row_total() const {
    return _rowTotal;
}
