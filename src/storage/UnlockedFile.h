#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#include "model/UnlockedSet.h"
#include "storage/NativeSegmentFile.h"

/**
 * @brief the list of the sets that were stored although the sync verdict rejected them,
 *        one CSV row per set (design 4.21)
 *
 * columns: tick,verdict,max_offset_us,stored_channels. the channels are joined with ';'.
 * a row is not handed to the disk when it is written: with a dead channel every set is a row,
 * 30 a second. sync() does that, and the store stage calls it when a segment file is closed.
 * file I/O blocks: use from the store thread only
 */
class UnlockedFile {
public:
    UnlockedFile();

    bool open(const std::filesystem::path& path);
    bool append(const unlocked_set_record& record);
    bool sync();
    void close();

    uint64_t get_row_total() const;

private:
    bool writeLine(const std::string& line);

    NativeSegmentFile _file;
    bool _isOpen;
    uint64_t _rowTotal;
};
