#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>

#include "storage/SegmentWriter.h"

/**
 * @brief the list of finished segment files of one run, one CSV row per file
 *
 * columns: segment,channel,file,first_tick,last_tick,packets,bytes,cut_mode,starts_with_keyframe.
 * every row is flushed when it is written, so the index is usable after an abnormal end.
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
    std::ofstream _file;
    uint64_t _rowTotal;
};
