#pragma once

#include <cstddef>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "app/ControlDispatcher.h"
#include "component/StatusBuilder.h"
#include "config/AppConfig.h"
#include "model/SensorSample.h"
#include "pipeline/CapturePipeline.h"
#include "sensor/SensorCollector.h"
#include "storage/DiskGuard.h"

/**
 * @brief starts and stops the capture pipeline while the process stays alive
 *
 * a stop command ends the pipeline after it saved what was queued; a start command builds a
 * new pipeline, which writes into a new session folder (user decision 2026-11-29). a change of
 * the channel count is a stop followed by a start with the first N configured channels.
 * the sensors are read while
 * the pipeline runs and recorded into the same session folder.
 *
 * start(), stop() and set_channel_count() belong to the controlling thread, which reaches them
 * through the ControlDispatcher: they are the effects of the control path. takeChannelChangeFailure()
 * belongs to that thread too. set_channel_count() changes a running pipeline without stopping it
 * (design 4.22); it blocks while the pipeline is still starting. hasEnded(),
 * isRunning(), makeStatusInput() and get_pipeline_status() are safe from any thread
 */
class CollectorController : public IControlTarget {
public:
    explicit CollectorController(const app_config& config);
    ~CollectorController() override;

    CollectorController(const CollectorController&) = delete;
    CollectorController& operator=(const CollectorController&) = delete;

    /**
     * @return false when the pipeline is already running or could not be started. the reason is logged
     */
    bool start() override;

    /**
     * @brief asks the pipeline to stop and blocks until it has saved what was queued
     * @return how the run ended. ok when nothing was running
     */
    pipeline_result stop() override;

    /**
     * @brief the number of channels the next start uses
     * @return false when the count is outside 3 to 4 or above the configured channels
     */
    bool set_channel_count(size_t count) override;

    size_t get_channel_count() const override;

    /**
     * @return true once after a channel that was let into the running pipeline could not come.
     *         the channel count is then back at what the pipeline has
     */
    bool takeChannelChangeFailure();
    bool isRunning() const;

    /**
     * @return true when the pipeline ended without a stop request: a source ended or a stage failed
     */
    bool hasEnded() const;

    /**
     * @brief what one status is built from. one caller only: it takes the period worst offset
     */
    status_input makeStatusInput();

    pipeline_status get_pipeline_status() const;

private:
    void startSensors(CapturePipeline* running);

    app_config _config;

    mutable std::mutex _mutex;
    std::unique_ptr<CapturePipeline> _pipeline;  // guarded by _mutex. null while stopped
    pipeline_status _lastStatus;                 // guarded by _mutex. of the run that ended last
    size_t _channelCount;                        // guarded by _mutex
    pipeline_result _result;                     // written by the waiter, read after it was joined

    // made at every start and used by the controlling thread only. the pipeline and the sensor
    // collector of that start hold it as well
    std::shared_ptr<DiskGuard> _diskGuard;

    // created and destroyed by the controlling thread, read by the others under _mutex
    std::unique_ptr<SensorCollector> _sensors;  // guarded by _mutex. null while stopped
    std::optional<sensor_sample> _lastSample;   // guarded by _mutex. latest reading of the run that ended last
    std::vector<std::string> _lastSensorFiles;  // guarded by _mutex. of the run that ended last

    std::thread _waiter;       // blocks in CapturePipeline::wait()
    std::atomic<bool> _ended;  // set by the waiter when the stages have ended
};
