#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "encoder/IEncoder.h"
#include "model/CollectorStatus.h"
#include "model/SegmentCutMode.h"
#include "model/VideoFrame.h"
#include "pipeline/IStageQueue.h"
#include "pipeline/StageQueueFactory.h"
#include "pipeline/TickTrigger.h"
#include "storage/DiskGuard.h"
#include "storage/ISegmentFile.h"

// what the encode stage does with a set that failed the sync verdict (design 4.21)
enum class rejected_set_policy {
    drop,  // not encoded. the assignment asks for this one
    store  // the channels it has are encoded and stored, and the set is listed in unlocked.csv
};

struct pipeline_config {
    std::string collectorId;  // first part of the name of the folder this run writes into
    int fps = 0;              // common capture rate of all channels
    std::string encoderPreset;
    bool encoderZeroLatency = false;
    int encoderThreads = 0;
    size_t frameQueueCapacity = 0;   // frames waiting between capture and encode, all channels together
    size_t packetQueueCapacity = 0;  // packets waiting between encode and store, all channels together
    // the implementation of both queues. the mutex queue is the one the assignment asks for
    stage_queue_backend queueBackend = stage_queue_backend::mutex;
    std::filesystem::path outputRoot;
    uint64_t segmentSeconds = 0;
    segment_cut_mode cutMode = segment_cut_mode::force_keyframe;
    // makes the file of a segment. empty: a file of the operating system. a test puts a failing one here
    segment_file_factory_t segmentFileFactory;
    // asked before a segment file is opened (design 4.23). empty: every file is opened
    std::shared_ptr<DiskGuard> diskGuard;
    // how long the stages may go on saving what is queued after a stop request. zero means no limit
    std::chrono::milliseconds drainLimit{0};
    // how long the release of a tick waits for a channel that is not ready. zero never waits
    std::chrono::milliseconds releaseWaitLimit{8};
    // how the capture threads wait for a tick (design 4.20)
    tick_wait_mode tickWait = tick_wait_mode::spin;
    // what happens to a set the sync verdict rejects (design 4.21)
    rejected_set_policy rejectedSet = rejected_set_policy::drop;
    // channels the run has room for: a channel may come while it runs (design 4.22). zero, or less
    // than the channels it starts with: no more than those
    size_t channelCapacity = 0;
};

struct channel_status {
    size_t id = 0;
    double fps = 0.0;  // frames captured per second, measured over the last second
    uint64_t capturedTotal = 0;
    uint64_t queueLength = 0;  // frames of this channel waiting for the encode stage
    // why a set fails, per channel: a tick without a frame makes the set incomplete, a late stamp widens the offset
    uint64_t skippedTickTotal = 0;              // ticks passed while the next picture was not ready yet
    std::chrono::nanoseconds worstRead{0};      // longest time one read of the source took
    std::chrono::nanoseconds worstLateness{0};  // largest stamp time minus tick time
    // how long a picture waited between its arrival at the source and its tick (design 4.1)
    uint64_t stampedPictureTotal = 0;  // captured pictures whose source gave an arrival time
    std::chrono::nanoseconds lastPictureAge{0};
    std::chrono::nanoseconds worstPictureAge{0};
    bool storing = true;             // false from a failed write until a keyframe is stored again
    uint64_t writeFailureTotal = 0;  // packets of this channel that were not stored
};

struct pipeline_status {
    std::vector<channel_status> channels;
    sync_stats sync;
    stage_queue_stats frameQueue;
    stage_queue_stats packetQueue;
    stage_queue_backend queueBackend = stage_queue_backend::mutex;
    uint64_t encodedSetTotal = 0;
    uint64_t unlockedStoredTotal = 0;  // rejected sets that were encoded all the same (design 4.21)
    uint64_t storedPacketTotal = 0;
    uint64_t writeFailureTotal = 0;
    uint64_t discardedAtStopTotal = 0;  // frames and packets given up when the drain limit ran out
    uint64_t delayedTickTotal = 0;      // ticks released late for every channel because one was waited for
    uint64_t unwaitedTickTotal = 0;     // ticks released without every channel: the wait limit ran out
    std::filesystem::path sessionDirectory;
    std::chrono::system_clock::time_point sessionStart;  // wall clock time of capture tick 0
    // closed segment files as "session folder/file", oldest first, at most MAX_REPORTED_FILES
    std::vector<std::string> closedFiles;
};

struct pipeline_result {
    bool ok = false;
    std::string error;  // what the first failed stage reported
};

using encoder_factory_t = std::function<std::unique_ptr<IEncoder>()>;
