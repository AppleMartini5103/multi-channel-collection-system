#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "encoder/IEncoder.h"
#include "model/CollectorStatus.h"
#include "model/VideoFrame.h"
#include "pipeline/FrameClock.h"
#include "pipeline/IStageQueue.h"
#include "pipeline/StageQueueFactory.h"
#include "pipeline/TickTrigger.h"
#include "source/IVideoSource.h"
#include "storage/SegmentWriter.h"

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
    // how long the stages may go on saving what is queued after a stop request. zero means no limit
    std::chrono::milliseconds drainLimit{0};
    // how long the release of a tick waits for a channel that is not ready. zero never waits
    std::chrono::milliseconds releaseWaitLimit{8};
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
    bool storing = true;                        // false from a failed write until a keyframe is stored again
    uint64_t writeFailureTotal = 0;             // packets of this channel that were not stored
};

struct pipeline_status {
    std::vector<channel_status> channels;
    sync_stats sync;
    stage_queue_stats frameQueue;
    stage_queue_stats packetQueue;
    stage_queue_backend queueBackend = stage_queue_backend::mutex;
    uint64_t encodedSetTotal = 0;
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

/**
 * @brief capture threads -> encode thread -> store thread (assignment 3.3)
 *
 * one capture thread per channel takes a picture on every common tick and stamps it; one trigger
 * thread releases
 * them all at the tick. the encode thread groups the frames by tick, lets only the sets through whose timestamps are
 * within the tolerance, and encodes them. the store thread writes the packets into segment files. the stages are joined
 * by bounded queues that drop the oldest item when full; every drop is counted. each thread reports its end, or the
 * exception that ended it, through a std::future.
 *
 * start(), requestStop(), wait() and get_status() may be called from any one controlling thread;
 * requestStop() and get_status() are also safe from other threads
 */
class CapturePipeline {
public:
    CapturePipeline(const pipeline_config& config, std::vector<std::unique_ptr<IVideoSource>> sources,
                    encoder_factory_t encoderFactory);
    ~CapturePipeline();

    CapturePipeline(const CapturePipeline&) = delete;
    CapturePipeline& operator=(const CapturePipeline&) = delete;

    /**
     * @return false when the configuration is refused. the reason is logged. nothing is started then
     */
    bool start();

    void requestStop();

    /**
     * @brief blocks until every stage has ended, then reports how they ended
     */
    pipeline_result wait();

    pipeline_status get_status() const;

    /**
     * @brief the worst timestamp difference between channels since the previous call, then starts over
     *
     * a worst value cannot be derived from two running totals, so the pipeline keeps this one
     * apart from sync_stats::worstOffset. one caller only: a second reader would see what is left
     * after the first. safe from any thread
     */
    std::chrono::nanoseconds takePeriodWorstOffset();

private:
    struct queued_packet {
        size_t channel = 0;
        encoded_packet packet;
    };

    // opened once every source is open: the capture threads then share one clock
    struct start_gate {
        mutable std::mutex mutex;
        std::condition_variable changed;
        size_t readyCount = 0;            // guarded by mutex
        bool failed = false;              // guarded by mutex
        bool open = false;                // guarded by mutex
        std::optional<FrameClock> clock;  // guarded by mutex until open, read-only afterwards
        // created with the clock. guarded by mutex until open, the pointer is read-only afterwards
        std::unique_ptr<TickTrigger> trigger;
        std::vector<video_source_info> infos;  // guarded by mutex until open, read-only afterwards
        std::chrono::system_clock::time_point tickZeroWall;
    };

    void runCapture(size_t channel);
    void runEncode();
    void runStore();
    bool waitForGate();
    // marks the start as failed and lets every thread that waits for it go
    void failGate();
    // true once the start is decided either way, or a stop was requested
    bool isGateSettled();
    void onCaptureEnded();
    bool isDrainOver() const;

    template <typename Body>
    void runStage(std::promise<void>& done, const char* name, Body body);

    pipeline_config _config;
    std::vector<std::unique_ptr<IVideoSource>> _sources;
    encoder_factory_t _encoderFactory;
    size_t _channelCount;

    // built once in the constructor and never replaced
    const std::unique_ptr<IStageQueue<video_frame>> _frameQueue;
    const std::unique_ptr<IStageQueue<queued_packet>> _packetQueue;
    start_gate _gate;

    std::atomic<bool> _stopRequested;
    std::atomic<int64_t> _stopTimeNs;  // steady clock time of the stop request
    std::atomic<size_t> _activeCaptures;
    std::atomic<bool> _storeEnded;                          // true once the store stage takes no more packets
    std::unique_ptr<std::atomic<int64_t>[]> _queuedFrames;  // per channel
    // per channel: the store stage asks the encode stage for a keyframe, so that a channel whose
    // write failed can start a new file without waiting for the encoder's own next keyframe
    std::unique_ptr<std::atomic<bool>[]> _keyframeRequests;

    mutable std::mutex _statusMutex;
    pipeline_status _status;                         // guarded by _statusMutex
    std::chrono::nanoseconds _periodWorstOffset{0};  // guarded by _statusMutex

    std::vector<std::thread> _threads;
    std::vector<std::promise<void>> _promises;
    std::vector<std::future<void>> _futures;
    bool _started;
};
