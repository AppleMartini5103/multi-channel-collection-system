#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "model/UnlockedSet.h"
#include "model/VideoFrame.h"
#include "pipeline/ChannelPlan.h"
#include "pipeline/FrameClock.h"
#include "pipeline/IStageQueue.h"
#include "pipeline/PipelineTypes.h"
#include "pipeline/TickTrigger.h"
#include "source/IVideoSource.h"

// what the encode stage hands to the store stage
struct queued_packet {
    size_t channel = 0;
    encoded_packet packet;
    // with a value the item is no packet: it is the record of a rejected set that is stored
    // (design 4.21). it comes before the packets of that set
    std::optional<unlocked_set_record> unlocked;
    // true: the item is no packet either. the channel has left, what its encoder held came before
    // this item, and its file is closed now (design 4.22)
    bool endOfChannel = false;
};

/**
 * @brief what the stages of one run share: the two queues, the start gate with the common clock,
 *        the stop request and the status
 *
 * a stage knows this class and its own collaborators, never another stage (design 3.3). every
 * variable that more than one thread touches lives here, next to the lock or the atomic that
 * guards it. every method is safe from any thread unless it says otherwise
 */
class StageContext {
public:
    StageContext(const pipeline_config& config, size_t channelCount);

    StageContext(const StageContext&) = delete;
    StageContext& operator=(const StageContext&) = delete;

    /**
     * @brief sizes the per-channel entries. call once, before any stage runs
     */
    void prepare();

    const pipeline_config& get_config() const;
    // channels the run began with
    size_t get_channel_count() const;
    // channels the run has room for. every per-channel entry exists for all of them
    size_t get_channel_capacity() const;
    // how many channels each tick has (design 4.22). changed through the trigger only, once it exists
    ChannelPlan& get_plan();
    const ChannelPlan& get_plan() const;
    IStageQueue<video_frame>& get_frame_queue();
    IStageQueue<queued_packet>& get_packet_queue();

    // stop
    void requestStop();
    bool isStopRequested() const;
    /**
     * @return true once a stop was requested and the drain limit of the configuration has passed
     */
    bool isDrainOver() const;

    // start gate: opened once every source has its first picture, so that all channels share one clock
    /**
     * @brief a capture stage has its first picture. the last channel creates the clock and opens the gate
     */
    void markChannelReady(size_t channel, const video_source_info& info);
    /**
     * @brief the start failed: every thread that waits for the gate is let go
     */
    void failGate();
    /**
     * @return true once the start is decided either way, or a stop was requested
     */
    bool isGateSettled() const;
    /**
     * @brief blocks until the common clock exists
     * @return false when the pipeline is stopping or a source failed
     */
    bool waitForGate();

    // valid only after waitForGate() returned true
    const FrameClock& get_clock() const;
    // the trigger synchronises itself: handing it out does not change this object
    TickTrigger& get_trigger() const;
    video_source_info get_source_info(size_t channel) const;
    /**
     * @brief the picture size of a channel that comes while the run goes on. an unknown channel is ignored
     */
    void set_source_info(size_t channel, const video_source_info& info);
    std::chrono::system_clock::time_point get_tick_zero_wall() const;

    // frames of a channel between the capture and the encode stage. an unknown channel is ignored
    void addQueuedFrame(size_t channel);
    void removeQueuedFrame(size_t channel);

    // the store stage asks the encode stage for a keyframe, so that a channel whose write failed
    // can start a new file without waiting for the encoder's own next keyframe (design 4.16)
    void requestKeyframe(size_t channel);
    /**
     * @return true when a keyframe was asked for since the last call. the request is taken
     */
    bool takeKeyframeRequest(size_t channel);

    // true once the store stage takes no more packets: the encode stage stops waiting for room
    void markStoreEnded();
    bool hasStoreEnded() const;

    // status
    /**
     * @param change called with the status while its lock is held. must not block or call back in here
     */
    template <typename Change>
    void updateStatus(Change change) {
        const std::lock_guard<std::mutex> lock(_statusMutex);
        change(_status);
    }
    void recordVerdict(const sync_stats& stats, std::chrono::nanoseconds offset);
    pipeline_status get_status() const;
    /**
     * @brief the worst timestamp difference between channels since the previous call, then starts over
     */
    std::chrono::nanoseconds takePeriodWorstOffset();

private:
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
        std::vector<video_source_info> infos;  // guarded by mutex
        std::chrono::system_clock::time_point tickZeroWall;
    };

    const pipeline_config _config;
    const size_t _channelCount;
    const size_t _channelCapacity;
    ChannelPlan _plan;  // guards itself

    // built once in the constructor and never replaced
    const std::unique_ptr<IStageQueue<video_frame>> _frameQueue;
    const std::unique_ptr<IStageQueue<queued_packet>> _packetQueue;
    start_gate _gate;

    std::atomic<bool> _stopRequested;
    std::atomic<int64_t> _stopTimeNs;  // steady clock time of the stop request
    std::atomic<bool> _storeEnded;
    std::unique_ptr<std::atomic<int64_t>[]> _queuedFrames;   // per channel
    std::unique_ptr<std::atomic<bool>[]> _keyframeRequests;  // per channel

    mutable std::mutex _statusMutex;
    pipeline_status _status;                         // guarded by _statusMutex
    std::chrono::nanoseconds _periodWorstOffset{0};  // guarded by _statusMutex
};
