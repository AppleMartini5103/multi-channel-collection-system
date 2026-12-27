#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include "pipeline/CaptureStage.h"
#include "pipeline/EncodeStage.h"
#include "pipeline/PipelineTypes.h"
#include "pipeline/StageContext.h"
#include "pipeline/StoreStage.h"
#include "source/IVideoSource.h"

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

    // channel count change while the run goes on (design 4.22). called by the controlling thread
    /**
     * @brief takes the last channel out. the others are not touched: no tick of theirs is lost
     *
     * waits for the start of the ticks first. the channel has left when this returns true: its
     * capture thread ends at the tick the change begins with, the encode and the store stage
     * follow when they reach that tick
     * @return false when refused. the reason is logged, and nothing is changed
     */
    bool removeChannel();
    /**
     * @brief lets one more channel in. the others are not touched
     *
     * waits for the start of the ticks first. the source is opened on the new capture thread,
     * which takes as long as the source needs: the channel has its first tick after that. a
     * source that cannot be used leaves the run as it was; takeChannelChangeFailure() tells
     * @param source used by the new capture thread only
     * @return false when refused. the reason is logged, and nothing is changed
     */
    bool addChannel(std::unique_ptr<IVideoSource> source);
    /**
     * @return true once after a channel that was let in could not come
     */
    bool takeChannelChangeFailure();
    /**
     * @return channels the run has, or will have at the tick the latest change begins with. a
     *         channel that was let in counts once it has its first picture
     */
    size_t get_channel_count() const;

    /**
     * @brief the worst timestamp difference between channels since the previous call, then starts over
     *
     * a worst value cannot be derived from two running totals, so the pipeline keeps this one
     * apart from sync_stats::worstOffset. one caller only: a second reader would see what is left
     * after the first. safe from any thread
     */
    std::chrono::nanoseconds takePeriodWorstOffset();

private:
    // the capture thread of one channel and what belongs to it. written by the controlling thread
    // before the thread starts and after it was joined, read by the thread in between
    struct capture_slot {
        std::unique_ptr<IVideoSource> source;
        std::unique_ptr<CaptureStage> stage;
        std::thread thread;
        std::promise<void> done;
        std::future<void> result;
    };

    void onCaptureEnded();

    template <typename Body>
    void runStage(std::promise<void>& done, const char* name, Body body);

    // joining: the channel comes while the run goes on
    void startCapture(size_t channel, bool joining);
    // waits for the start of the ticks. false, with the reason logged, when the channels cannot change now
    bool canChangeChannels(const char* change);

    size_t _channelCount;  // channels the run starts with
    bool _hasEncoderFactory;

    // what the stages share. the stages below hold a reference to it: declared before them
    StageContext _context;
    // one place per channel there is room for (P5). sized in the constructor and never resized:
    // the threads keep references into it
    std::vector<capture_slot> _captures;
    EncodeStage _encodeStage;
    StoreStage _storeStage;

    std::atomic<size_t> _activeCaptures;
    std::atomic<bool> _joining;     // a channel was let in and has not come yet
    std::atomic<bool> _joinFailed;  // a channel that was let in could not come. taken once
    // the encode and the store thread
    std::vector<std::thread> _threads;
    std::vector<std::promise<void>> _promises;
    std::vector<std::future<void>> _futures;
    bool _started;
};
