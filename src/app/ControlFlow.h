#pragma once

#include <cstddef>

#include <string>
#include <vector>

// what can happen to the collector on its control path (user decision 2026-12-06). commands of
// the broker and the events of the program itself take the same way: an action goes in, the
// reducer answers with the next state and the effects to carry out
enum class control_action_type {
    start,           // command start, and the start of the program
    stop,            // command stop
    set_channels,    // command set_channels
    pipeline_ended,  // a source ended or a stage failed: nobody asked for it
    shutdown,        // a stop signal or the end of the run time
    start_failed,    // the effect start_pipeline could not start the pipeline
    // the channel count was not changed, at once or after the source of the new channel failed
    // (design 4.22). channelCount is the count the collector really has
    channel_change_failed
};

struct control_action {
    control_action_type type = control_action_type::stop;
    size_t channelCount = 0;  // set_channels and channel_change_failed only
};

struct control_state {
    bool running = false;           // the pipeline is collecting
    bool finished = false;          // the program is to end
    size_t channelCount = 0;        // channels the next start uses
    size_t configuredChannels = 0;  // channels of the settings file. never changes
};

enum class control_effect_type {
    start_pipeline,
    stop_pipeline,
    set_channel_count
};

struct control_effect {
    control_effect_type type = control_effect_type::stop_pipeline;
    size_t channelCount = 0;  // set_channel_count only
};

struct control_reduction {
    control_state state;
    std::vector<control_effect> effects;  // in the order they are carried out
    std::string refusal;                  // why the action changed nothing. empty when it was accepted
};

/**
 * @brief the next state and the effects of one action
 *
 * pure: no I/O, no clock, no shared state. the same state and action give the same answer
 */
control_reduction reduceControl(const control_state& state, const control_action& action);

const char* toText(control_action_type type);
