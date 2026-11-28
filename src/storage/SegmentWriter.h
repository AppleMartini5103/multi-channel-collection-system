#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "encoder/IEncoder.h"

// how a new file starts at a segment boundary
enum class segment_cut_mode {
    force_keyframe,  // the new file starts at a keyframe, so it decodes on its own
    plain_cut        // the stream is cut at the boundary wherever it falls
};

const char* toText(segment_cut_mode mode);

// one finished file, as written to the index
struct segment_record {
    uint64_t segment = 0;  // tick / segmentTicks of the first packet
    size_t channel = 0;
    std::string fileName;
    uint64_t firstTick = 0;
    uint64_t lastTick = 0;
    uint64_t packetCount = 0;
    uint64_t byteCount = 0;
    segment_cut_mode cutMode = segment_cut_mode::force_keyframe;
    bool startsWithKeyframe = false;
};

struct segment_writer_config {
    std::filesystem::path directory;
    size_t channel = 0;
    int fps = 0;
    uint64_t segmentTicks = 0;  // length of one file in capture ticks: interval in seconds * fps
    segment_cut_mode cutMode = segment_cut_mode::force_keyframe;
    std::chrono::system_clock::time_point tickZeroTime;  // wall clock time of tick 0, for the file names
};

/**
 * @brief writes the H.264 stream of one channel into a new file per interval (assignment 3.4)
 *
 * the boundary is counted in capture ticks, so it does not depend on when the store thread runs.
 * file I/O blocks: use from the store thread only
 */
class SegmentWriter {
public:
    explicit SegmentWriter(const segment_writer_config& config);
    ~SegmentWriter();

    SegmentWriter(const SegmentWriter&) = delete;
    SegmentWriter& operator=(const SegmentWriter&) = delete;

    /**
     * @param closed a record is appended for every file this call finished
     * @return false when the packet could not be written. the reason is logged
     */
    bool write(const encoded_packet& packet, std::vector<segment_record>& closed);

    /**
     * @brief finishes the file in progress
     */
    void close(std::vector<segment_record>& closed);

private:
    bool openSegment(const encoded_packet& packet);
    void closeSegment(std::vector<segment_record>& closed);

    segment_writer_config _config;
    std::ofstream _file;
    segment_record _current;
    bool _isOpen;
};
