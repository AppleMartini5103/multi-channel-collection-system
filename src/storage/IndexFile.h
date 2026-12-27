#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include "storage/NativeSegmentFile.h"
#include "storage/SegmentWriter.h"

/**
 * @brief the list of finished segment files of one run, one CSV row per file
 *
 * columns: segment,channel,file,first_tick,last_tick,packets,bytes,cut_mode,starts_with_keyframe.
 * every row is handed to the disk when it is written (design 4.17), so the index is usable after
 * an abnormal end and after a power cut.
 * file I/O blocks: use from the store thread only
 */
class IndexFile {
public:
    IndexFile();

    bool open(const std::filesystem::path& path);
    bool append(const segment_record& record);
    void close();

    uint64_t get_row_total() const;

private:
    bool writeLine(const std::string& line);

    NativeSegmentFile _file;
    bool _isOpen;
    uint64_t _rowTotal;
};
