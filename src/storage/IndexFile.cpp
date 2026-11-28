#include "storage/IndexFile.h"

#include "util/log/Logger.h"

IndexFile::IndexFile()
    : _rowTotal(0) {
}

bool IndexFile::open(const std::filesystem::path& path) {
    close();
    _rowTotal = 0;
    _file.open(path, std::ios::trunc);
    if (!_file) {
        LOG_ERROR(store, sys, "index open failed path={}", path.string());
        return false;
    }
    _file << "segment,channel,file,first_tick,last_tick,packets,bytes,cut_mode,starts_with_keyframe\n";
    _file.flush();
    return static_cast<bool>(_file);
}

bool IndexFile::append(const segment_record& record) {
    if (!_file.is_open()) {
        return false;
    }
    _file << record.segment << ',' << record.channel << ',' << record.fileName << ',' << record.firstTick << ','
          << record.lastTick << ',' << record.packetCount << ',' << record.byteCount << ',' << toText(record.cutMode)
          << ',' << (record.startsWithKeyframe ? 1 : 0) << '\n';
    _file.flush();
    if (!_file) {
        LOG_ERROR(store, sys, "index write failed file={}", record.fileName);
        return false;
    }
    _rowTotal += 1;
    return true;
}

void IndexFile::close() {
    if (_file.is_open()) {
        _file.close();
    }
}

uint64_t IndexFile::get_row_total() const {
    return _rowTotal;
}
