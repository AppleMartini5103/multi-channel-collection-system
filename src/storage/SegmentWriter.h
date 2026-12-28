#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "encoder/IEncoder.h"
#include "model/SegmentCutMode.h"
#include "storage/DiskGuard.h"
#include "storage/ISegmentFile.h"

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
    segment_file_factory_t makeFile;       // makes the file of a segment. empty: a file of the operating system
    std::shared_ptr<DiskGuard> diskGuard;  // asked before a file is opened. empty: every file is opened
};

/**
 * @brief writes the H.264 stream of one channel into a new file per interval (assignment 3.4)
 *
 * the boundary is counted in capture ticks, so it does not depend on when the store thread runs.
 * file I/O blocks: use from the store thread only
 *
 * a failed open or write does not end the channel (design 4.16): the file is closed with what was
 * written, the packets up to the next keyframe are dropped and counted, and that keyframe starts
 * a new file
 */
class SegmentWriter {
public:
    explicit SegmentWriter(const segment_writer_config& config);
    ~SegmentWriter();

    SegmentWriter(const SegmentWriter&) = delete;
    SegmentWriter& operator=(const SegmentWriter&) = delete;

    /**
     * @param closed a record is appended for every file this call finished
     * @return false when the packet was not stored. the start and the end of a failure are logged
     */
    bool write(const encoded_packet& packet, std::vector<segment_record>& closed);

    /**
     * @return false from a failed open or write until a keyframe is stored again, and for good
     * once the disk guard refused a file
     */
    bool isStoring() const;

    /**
     * @return true while only a keyframe can be stored: the caller may ask the encoder for one
     */
    bool needsKeyframe() const;

    /**
     * @return packets of this channel that were not stored since the writer was made
     */
    uint64_t get_failure_total() const;

    /**
     * @brief finishes the file in progress
     */
    void close(std::vector<segment_record>& closed);

private:
    bool openSegment(const encoded_packet& packet);
    void closeSegment(std::vector<segment_record>& closed);
    void abandonSegment(std::vector<segment_record>& closed);
    bool dropPacket();

    segment_writer_config _config;
    std::unique_ptr<ISegmentFile> _file;
    segment_record _current;
    bool _isOpen;
    bool _awaitingKeyframe;      // a failure happened: nothing is stored before the next keyframe
    bool _isGuardStopped;        // the disk guard refused a file: nothing is stored until a new session
    uint64_t _failureTotal;      // packets not stored since the writer was made
    uint64_t _lostSinceFailure;  // packets not stored since the failure in progress began
};
