#pragma once

#include <cstddef>

#include "app/ControlFlow.h"
#include "pipeline/CapturePipeline.h"

/**
 * @brief what the effects of the control path act on
 */
class IControlTarget {
public:
    virtual ~IControlTarget() = default;

    /**
     * @return false when the pipeline could not be started
     */
    virtual bool start() = 0;

    /**
     * @brief blocks until the pipeline has saved what was queued
     */
    virtual pipeline_result stop() = 0;

    /**
     * @brief changes the channel count, of the running pipeline too (design 4.22)
     * @return false when the count is not taken. the target keeps the count it had
     */
    virtual bool set_channel_count(size_t count) = 0;

    /**
     * @return the channel count the target really has
     */
    virtual size_t get_channel_count() const = 0;
};

/**
 * @brief the one way into the control path: takes an action, asks the reducer, carries out the effects
 *
 * belongs to one thread, the main thread of the collector (P1). dispatch() blocks while the
 * pipeline stops
 */
class ControlDispatcher {
public:
    /**
     * @param target outlives the dispatcher
     * @param channelCount channels the first start uses
     * @param configuredChannels channels of the settings file
     */
    ControlDispatcher(IControlTarget& target, size_t channelCount, size_t configuredChannels);

    void dispatch(const control_action& action);

    const control_state& get_state() const;

    /**
     * @return how the run that was stopped last ended. ok before the first stop
     */
    const pipeline_result& get_last_result() const;

private:
    void carryOut(const control_effect& effect);

    IControlTarget& _target;
    control_state _state;
    pipeline_result _lastResult;
};
