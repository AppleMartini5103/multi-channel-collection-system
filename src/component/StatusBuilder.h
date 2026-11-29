#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "model/CollectorStatus.h"
#include "model/SensorSample.h"
#include "model/VideoFrame.h"
#include "pipeline/CapturePipeline.h"

// everything one status is made from, read at one moment
struct status_input {
    pipeline_status pipeline;
    std::chrono::nanoseconds periodWorstOffset{0};  // CapturePipeline::takePeriodWorstOffset()
    std::optional<sensor_sample> sensor;
    collector_state state = collector_state::stopped;
    capture_clock_t::time_point now;
    std::chrono::system_clock::time_point wallNow;
};

/**
 * @brief turns the running totals of the pipeline into the status of one reporting period
 *
 * remembers the totals of the previous build, so that fps and locked describe the time since
 * then (user decision 2026-11-29). one status is built per period and the same status goes to
 * every receiver. pure logic: no clock, no thread, no lock. call build() from one thread
 */
class StatusBuilder {
public:
    /**
     * @param started when the period of the first status begins
     */
    StatusBuilder(std::string collectorId, int targetFps, capture_clock_t::time_point started);

    collector_status build(const status_input& input);

private:
    std::string _collectorId;
    int _targetFps;
    capture_clock_t::time_point _previousTime;
    std::vector<uint64_t> _previousCaptured;  // per channel
    uint64_t _previousVerified;
    uint64_t _previousRejected;
};
