#include <cstddef>

#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "app/ControlDispatcher.h"
#include "app/ControlFlow.h"

namespace {

control_state makeState(bool running, size_t channelCount, size_t configuredChannels = 4) {
    control_state state;
    state.running = running;
    state.channelCount = channelCount;
    state.configuredChannels = configuredChannels;
    return state;
}

control_action makeAction(control_action_type type, size_t channelCount = 0) {
    control_action action;
    action.type = type;
    action.channelCount = channelCount;
    return action;
}

std::vector<control_effect_type> typesOf(const std::vector<control_effect>& effects) {
    std::vector<control_effect_type> types;
    for (const control_effect& effect : effects) {
        types.push_back(effect.type);
    }
    return types;
}

// records what the dispatcher asks for, and can refuse to start
class FakeTarget final : public IControlTarget {
public:
    bool start() override {
        calls.push_back("start");
        return startOk;
    }

    pipeline_result stop() override {
        calls.push_back("stop");
        return stopResult;
    }

    bool set_channel_count(size_t count) override {
        calls.push_back("count=" + std::to_string(count));
        if (countOk) {
            channelCount = count;
        }
        return countOk;
    }

    size_t get_channel_count() const override {
        return channelCount;
    }

    std::vector<std::string> calls;
    bool startOk = true;
    bool countOk = true;
    size_t channelCount = 4;
    pipeline_result stopResult{true, ""};
};

}  // namespace

TEST_CASE("reduceControl starts a stopped collector", "[control]") {
    const control_reduction reduction = reduceControl(makeState(false, 4), makeAction(control_action_type::start));
    REQUIRE(reduction.state.running);
    REQUIRE_FALSE(reduction.state.finished);
    REQUIRE(typesOf(reduction.effects) == std::vector<control_effect_type>{control_effect_type::start_pipeline});
    REQUIRE(reduction.refusal.empty());
}

TEST_CASE("reduceControl refuses to start a running collector", "[control]") {
    const control_reduction reduction = reduceControl(makeState(true, 4), makeAction(control_action_type::start));
    REQUIRE(reduction.state.running);
    REQUIRE(reduction.effects.empty());
    REQUIRE(reduction.refusal == "already_running");
}

TEST_CASE("reduceControl stops a running collector and leaves a stopped one alone", "[control]") {
    control_reduction reduction = reduceControl(makeState(true, 4), makeAction(control_action_type::stop));
    REQUIRE_FALSE(reduction.state.running);
    REQUIRE_FALSE(reduction.state.finished);
    REQUIRE(typesOf(reduction.effects) == std::vector<control_effect_type>{control_effect_type::stop_pipeline});

    reduction = reduceControl(makeState(false, 4), makeAction(control_action_type::stop));
    REQUIRE_FALSE(reduction.state.running);
    REQUIRE(reduction.effects.empty());
    REQUIRE(reduction.refusal.empty());
}

TEST_CASE("reduceControl changes the channel count of a running collector without stopping it", "[control]") {
    const control_reduction reduction =
        reduceControl(makeState(true, 4), makeAction(control_action_type::set_channels, 3));
    REQUIRE(reduction.state.running);
    REQUIRE(reduction.state.channelCount == 3);
    // design 4.22: no stop and no start. the target changes the pipeline that runs
    REQUIRE(typesOf(reduction.effects) == std::vector<control_effect_type>{control_effect_type::set_channel_count});
    REQUIRE(reduction.effects[0].channelCount == 3);
}

TEST_CASE("reduceControl takes the channel count back when the change failed", "[control]") {
    // the count was 3, the change to 4 was assumed, and the collector says it still has 3
    control_reduction reduction =
        reduceControl(makeState(true, 4), makeAction(control_action_type::channel_change_failed, 3));
    REQUIRE(reduction.state.channelCount == 3);
    REQUIRE(reduction.state.running);
    REQUIRE(reduction.effects.empty());
    REQUIRE(reduction.refusal.empty());

    // the same when stopped
    reduction = reduceControl(makeState(false, 3), makeAction(control_action_type::channel_change_failed, 4));
    REQUIRE(reduction.state.channelCount == 4);
    REQUIRE_FALSE(reduction.state.running);
    REQUIRE(reduction.effects.empty());

    // P3: a count the collector cannot have is not taken over
    for (const size_t count : {size_t{0}, size_t{2}, size_t{5}}) {
        reduction = reduceControl(makeState(true, 4), makeAction(control_action_type::channel_change_failed, count));
        REQUIRE(reduction.state.channelCount == 4);
        REQUIRE(reduction.refusal == "bad_channel_count");
    }
    reduction = reduceControl(makeState(true, 3, 3), makeAction(control_action_type::channel_change_failed, 4));
    REQUIRE(reduction.state.channelCount == 3);
    REQUIRE(reduction.refusal == "bad_channel_count");
}

TEST_CASE("reduceControl keeps a stopped collector stopped when the channel count changes", "[control]") {
    const control_reduction reduction =
        reduceControl(makeState(false, 4), makeAction(control_action_type::set_channels, 3));
    REQUIRE_FALSE(reduction.state.running);
    REQUIRE(reduction.state.channelCount == 3);
    REQUIRE(typesOf(reduction.effects) == std::vector<control_effect_type>{control_effect_type::set_channel_count});
}

TEST_CASE("reduceControl does nothing for the channel count it already has", "[control]") {
    const control_reduction reduction =
        reduceControl(makeState(true, 3), makeAction(control_action_type::set_channels, 3));
    REQUIRE(reduction.state.running);
    REQUIRE(reduction.state.channelCount == 3);
    REQUIRE(reduction.effects.empty());
    REQUIRE(reduction.refusal.empty());
}

TEST_CASE("reduceControl refuses a channel count outside the limits or above the settings", "[control]") {
    // 3 channels configured: 4 is inside the limits of the assignment but is not there
    for (const size_t count : {size_t{0}, size_t{2}, size_t{5}, size_t{4}}) {
        const control_reduction reduction =
            reduceControl(makeState(true, 3, 3), makeAction(control_action_type::set_channels, count));
        REQUIRE(reduction.state.channelCount == 3);
        REQUIRE(reduction.state.running);
        REQUIRE(reduction.effects.empty());
        REQUIRE(reduction.refusal == "more_than_configured");
    }
}

TEST_CASE("reduceControl finishes when the pipeline ended by itself or the program is told to end", "[control]") {
    control_reduction reduction = reduceControl(makeState(true, 4), makeAction(control_action_type::pipeline_ended));
    REQUIRE_FALSE(reduction.state.running);
    REQUIRE(reduction.state.finished);
    // the stop collects how the run ended
    REQUIRE(typesOf(reduction.effects) == std::vector<control_effect_type>{control_effect_type::stop_pipeline});

    reduction = reduceControl(makeState(true, 4), makeAction(control_action_type::shutdown));
    REQUIRE_FALSE(reduction.state.running);
    REQUIRE(reduction.state.finished);
    REQUIRE(typesOf(reduction.effects) == std::vector<control_effect_type>{control_effect_type::stop_pipeline});

    // a stopped collector is stopped once more: that stop answers ok, which is the result of the program
    reduction = reduceControl(makeState(false, 4), makeAction(control_action_type::shutdown));
    REQUIRE(reduction.state.finished);
    REQUIRE(typesOf(reduction.effects) == std::vector<control_effect_type>{control_effect_type::stop_pipeline});
}

TEST_CASE("reduceControl takes a failed start back", "[control]") {
    const control_reduction reduction =
        reduceControl(makeState(true, 4), makeAction(control_action_type::start_failed));
    REQUIRE_FALSE(reduction.state.running);
    REQUIRE(reduction.effects.empty());
}

TEST_CASE("reduceControl changes nothing once the program is to end", "[control]") {
    control_state state = makeState(false, 4);
    state.finished = true;
    for (const control_action_type type :
         {control_action_type::start, control_action_type::stop, control_action_type::set_channels,
          control_action_type::pipeline_ended, control_action_type::channel_change_failed}) {
        const control_reduction reduction = reduceControl(state, makeAction(type, 3));
        REQUIRE(reduction.state.finished);
        REQUIRE_FALSE(reduction.state.running);
        REQUIRE(reduction.state.channelCount == 4);
        REQUIRE(reduction.effects.empty());
        REQUIRE(reduction.refusal == "finished");
    }
}

TEST_CASE("ControlDispatcher carries the effects out in order", "[control]") {
    FakeTarget target;
    ControlDispatcher dispatcher(target, 4, 4);
    REQUIRE_FALSE(dispatcher.get_state().running);
    REQUIRE(dispatcher.get_last_result().ok);

    dispatcher.dispatch(makeAction(control_action_type::start));
    REQUIRE(dispatcher.get_state().running);
    dispatcher.dispatch(makeAction(control_action_type::set_channels, 3));
    REQUIRE(dispatcher.get_state().running);
    REQUIRE(dispatcher.get_state().channelCount == 3);
    dispatcher.dispatch(makeAction(control_action_type::stop));
    REQUIRE_FALSE(dispatcher.get_state().running);

    // the channel count is changed while the pipeline runs: no stop and no start around it
    REQUIRE(target.calls == std::vector<std::string>{"start", "count=3", "stop"});
}

TEST_CASE("ControlDispatcher leaves the target alone for a refused action", "[control]") {
    FakeTarget target;
    ControlDispatcher dispatcher(target, 4, 4);
    dispatcher.dispatch(makeAction(control_action_type::start));
    dispatcher.dispatch(makeAction(control_action_type::start));
    dispatcher.dispatch(makeAction(control_action_type::set_channels, 7));
    REQUIRE(target.calls == std::vector<std::string>{"start"});
    REQUIRE(dispatcher.get_state().running);
    REQUIRE(dispatcher.get_state().channelCount == 4);
}

TEST_CASE("ControlDispatcher is stopped after a start that failed", "[control]") {
    FakeTarget target;
    target.startOk = false;
    ControlDispatcher dispatcher(target, 4, 4);
    dispatcher.dispatch(makeAction(control_action_type::start));
    REQUIRE_FALSE(dispatcher.get_state().running);

    // a later start is tried again, not refused as already running
    target.startOk = true;
    dispatcher.dispatch(makeAction(control_action_type::start));
    REQUIRE(dispatcher.get_state().running);
    REQUIRE(target.calls == std::vector<std::string>{"start", "start"});
}

TEST_CASE("ControlDispatcher keeps the channel count of the target when the target does not take the new one",
          "[control]") {
    FakeTarget target;
    ControlDispatcher dispatcher(target, 4, 4);
    dispatcher.dispatch(makeAction(control_action_type::start));
    target.countOk = false;
    dispatcher.dispatch(makeAction(control_action_type::set_channels, 3));
    // still running, with the four channels the target has
    REQUIRE(dispatcher.get_state().running);
    REQUIRE(dispatcher.get_state().channelCount == 4);
    REQUIRE_FALSE(dispatcher.get_state().finished);
    REQUIRE(target.calls == std::vector<std::string>{"start", "count=3"});

    // the same request is tried again, not taken for the count it already has
    target.countOk = true;
    dispatcher.dispatch(makeAction(control_action_type::set_channels, 3));
    REQUIRE(dispatcher.get_state().channelCount == 3);
    REQUIRE(target.calls == std::vector<std::string>{"start", "count=3", "count=3"});
}

TEST_CASE("ControlDispatcher takes over the channel count the collector reports after a change failed later",
          "[control]") {
    FakeTarget target;
    target.channelCount = 3;
    ControlDispatcher dispatcher(target, 3, 4);
    dispatcher.dispatch(makeAction(control_action_type::start));
    dispatcher.dispatch(makeAction(control_action_type::set_channels, 4));
    REQUIRE(dispatcher.get_state().channelCount == 4);
    // the source of the new channel did not open: the main loop reports what the collector has
    dispatcher.dispatch(makeAction(control_action_type::channel_change_failed, 3));
    REQUIRE(dispatcher.get_state().channelCount == 3);
    REQUIRE(dispatcher.get_state().running);
    REQUIRE(target.calls == std::vector<std::string>{"start", "count=4"});
}

TEST_CASE("ControlDispatcher keeps how the stopped run ended", "[control]") {
    FakeTarget target;
    target.stopResult = pipeline_result{false, "store failed"};
    ControlDispatcher dispatcher(target, 4, 4);
    dispatcher.dispatch(makeAction(control_action_type::start));
    dispatcher.dispatch(makeAction(control_action_type::pipeline_ended));
    REQUIRE(dispatcher.get_state().finished);
    REQUIRE_FALSE(dispatcher.get_last_result().ok);
    REQUIRE(dispatcher.get_last_result().error == "store failed");
    REQUIRE(target.calls == std::vector<std::string>{"start", "stop"});
}
