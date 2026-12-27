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

    /**
     * @brief the worst timestamp difference between channels since the previous call, then starts over
     *
     * a worst value cannot be derived from two running totals, so the pipeline keeps this one
     * apart from sync_stats::worstOffset. one caller only: a second reader would see what is left
     * after the first. safe from any thread
     */
    std::chrono::nanoseconds takePeriodWorstOffset();

private:
    void onCaptureEnded();

    template <typename Body>
    void runStage(std::promise<void>& done, const char* name, Body body);

    std::vector<std::unique_ptr<IVideoSource>> _sources;
    size_t _channelCount;
    bool _hasEncoderFactory;

    // what the stages share. the stages below hold a reference to it: declared before them
    StageContext _context;
    std::vector<CaptureStage> _captureStages;  // one per channel, filled by start()
    EncodeStage _encodeStage;
    StoreStage _storeStage;

    std::atomic<size_t> _activeCaptures;

    std::vector<std::thread> _threads;
    std::vector<std::promise<void>> _promises;
    std::vector<std::future<void>> _futures;
    bool _started;
};
