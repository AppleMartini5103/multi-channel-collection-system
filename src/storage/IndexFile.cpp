#include "storage/IndexFile.h"

#include <sstream>
#include <vector>

#include "util/log/Logger.h"

IndexFile::IndexFile()
    : _isOpen(false)
    , _rowTotal(0) {
}

bool IndexFile::writeLine(const std::string& line) {
    return _file.write(std::vector<uint8_t>(line.begin(), line.end())) && _file.sync();
}

bool IndexFile::open(const std::filesystem::path& path) {
    close();
    _rowTotal = 0;
    if (!_file.open(path)) {
        LOG_ERROR(store, sys, "index open failed path={}", path.string());
        return false;
    }
    _isOpen = true;
    return writeLine("segment,channel,file,first_tick,last_tick,packets,bytes,cut_mode,starts_with_keyframe\n");
}

bool IndexFile::append(const segment_record& record) {
    if (!_isOpen) {
        return false;
    }
    std::ostringstream line;
    line << record.segment << ',' << record.channel << ',' << record.fileName << ',' << record.firstTick << ','
         << record.lastTick << ',' << record.packetCount << ',' << record.byteCount << ',' << toText(record.cutMode)
         << ',' << (record.startsWithKeyframe ? 1 : 0) << '\n';
    if (!writeLine(line.str())) {
        LOG_ERROR(store, sys, "index write failed file={}", record.fileName);
        return false;
    }
    _rowTotal += 1;
    return true;
}

void IndexFile::close() {
    if (_isOpen) {
        _file.close();
        _isOpen = false;
    }
}

uint64_t IndexFile::get_row_total() const {
    return _rowTotal;
}
