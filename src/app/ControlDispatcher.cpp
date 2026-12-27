#include "app/ControlDispatcher.h"

#include "util/log/Logger.h"

ControlDispatcher::ControlDispatcher(IControlTarget& target, size_t channelCount, size_t configuredChannels)
    : _target(target) {
    _state.channelCount = channelCount;
    _state.configuredChannels = configuredChannels;
    _lastResult.ok = true;
}

void ControlDispatcher::dispatch(const control_action& action) {
    const control_reduction reduction = reduceControl(_state, action);
    if (!reduction.refusal.empty()) {
        LOG_WARN(app, cmd, "action refused action={} reason={} count={} running={}", toText(action.type),
                 reduction.refusal, action.channelCount, _state.running);
        return;
    }
    LOG_INFO(app, cmd, "action action={} count={} running={} effects={}", toText(action.type), action.channelCount,
             _state.running, reduction.effects.size());
    _state = reduction.state;
    for (const control_effect& effect : reduction.effects) {
        carryOut(effect);
    }
}

void ControlDispatcher::carryOut(const control_effect& effect) {
    switch (effect.type) {
        case control_effect_type::start_pipeline:
            if (!_target.start()) {
                // the reducer assumed the start: the failure goes back in as an action of its own
                control_action failed;
                failed.type = control_action_type::start_failed;
                dispatch(failed);
            }
            break;
        case control_effect_type::stop_pipeline:
            _lastResult = _target.stop();
            break;
        case control_effect_type::set_channel_count:
            if (!_target.set_channel_count(effect.channelCount)) {
                LOG_ERROR(app, cmd, "channel count not applied count={} channels={}", effect.channelCount,
                          _target.get_channel_count());
                // the reducer assumed the change: the count the target has goes back in as an action of its own
                control_action failed;
                failed.type = control_action_type::channel_change_failed;
                failed.channelCount = _target.get_channel_count();
                dispatch(failed);
            }
            break;
    }
}

const control_state& ControlDispatcher::get_state() const {
    return _state;
}

const pipeline_result& ControlDispatcher::get_last_result() const {
    return _lastResult;
}
