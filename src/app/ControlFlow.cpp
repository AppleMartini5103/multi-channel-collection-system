#include "app/ControlFlow.h"

#include "model/CaptureLimits.h"

namespace {

control_effect makeEffect(control_effect_type type, size_t channelCount = 0) {
    control_effect effect;
    effect.type = type;
    effect.channelCount = channelCount;
    return effect;
}

void reduceSetChannels(control_reduction& reduction, const control_state& state, size_t count) {
    if (!isValidChannelCount(count) || count > state.configuredChannels) {
        reduction.refusal = "more_than_configured";
        return;
    }
    if (count == state.channelCount) {
        return;
    }
    // assumed to be taken; channel_change_failed takes it back. running or not, it is one effect:
    // the target changes the pipeline that runs without stopping it (design 4.22)
    reduction.state.channelCount = count;
    reduction.effects.push_back(makeEffect(control_effect_type::set_channel_count, count));
}

}  // namespace

control_reduction reduceControl(const control_state& state, const control_action& action) {
    control_reduction reduction;
    reduction.state = state;
    if (state.finished) {
        reduction.refusal = "finished";
        return reduction;
    }
    switch (action.type) {
        case control_action_type::start:
            if (state.running) {
                reduction.refusal = "already_running";
                break;
            }
            // assumed to succeed; start_failed takes it back
            reduction.state.running = true;
            reduction.effects.push_back(makeEffect(control_effect_type::start_pipeline));
            break;
        case control_action_type::stop:
            if (state.running) {
                reduction.state.running = false;
                reduction.effects.push_back(makeEffect(control_effect_type::stop_pipeline));
            }
            break;
        case control_action_type::set_channels:
            reduceSetChannels(reduction, state, action.channelCount);
            break;
        case control_action_type::pipeline_ended:
            // the stages have ended by themselves; the stop collects how the run ended
            reduction.state.running = false;
            reduction.state.finished = true;
            reduction.effects.push_back(makeEffect(control_effect_type::stop_pipeline));
            break;
        case control_action_type::shutdown:
            // also when nothing runs: the stop of a stopped pipeline answers ok, and that is how the program ends
            reduction.effects.push_back(makeEffect(control_effect_type::stop_pipeline));
            reduction.state.running = false;
            reduction.state.finished = true;
            break;
        case control_action_type::start_failed:
            reduction.state.running = false;
            break;
        case control_action_type::channel_change_failed:
            // P3: the count the collector reports is taken over only when it is one it can have
            if (!isValidChannelCount(action.channelCount) || action.channelCount > state.configuredChannels) {
                reduction.refusal = "bad_channel_count";
                break;
            }
            reduction.state.channelCount = action.channelCount;
            break;
    }
    return reduction;
}

const char* toText(control_action_type type) {
    switch (type) {
        case control_action_type::start:
            return "start";
        case control_action_type::stop:
            return "stop";
        case control_action_type::set_channels:
            return "set_channels";
        case control_action_type::pipeline_ended:
            return "pipeline_ended";
        case control_action_type::shutdown:
            return "shutdown";
        case control_action_type::start_failed:
            return "start_failed";
        case control_action_type::channel_change_failed:
            return "channel_change_failed";
    }
    return "unknown";
}
