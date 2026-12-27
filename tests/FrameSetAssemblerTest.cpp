#include <cstddef>
#include <cstdint>

#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "pipeline/ChannelPlan.h"
#include "pipeline/FrameSetAssembler.h"

namespace {

constexpr size_t TEST_CHANNEL_COUNT = 3;
constexpr size_t TEST_MAX_WAITING_SETS = 2;

video_frame makeFrame(size_t channel, uint64_t tick) {
    video_frame frame;
    frame.channel = channel;
    frame.tick = tick;
    return frame;
}

void addWholeSet(FrameSetAssembler& assembler, uint64_t tick, std::vector<frame_set>& ready) {
    for (size_t channel = 0; channel < TEST_CHANNEL_COUNT; ++channel) {
        assembler.add(makeFrame(channel, tick), ready);
    }
}

}  // namespace

TEST_CASE("FrameSetAssembler hands a set on when its last channel arrives") {
    FrameSetAssembler assembler(TEST_CHANNEL_COUNT, TEST_MAX_WAITING_SETS);
    std::vector<frame_set> ready;

    assembler.add(makeFrame(0, 7), ready);
    assembler.add(makeFrame(1, 7), ready);
    REQUIRE(ready.empty());
    assembler.add(makeFrame(2, 7), ready);

    REQUIRE(ready.size() == 1);
    REQUIRE(ready[0].tick == 7);
    REQUIRE(ready[0].frames.size() == TEST_CHANNEL_COUNT);
    REQUIRE(assembler.get_stats().completeTotal == 1);
}

TEST_CASE("FrameSetAssembler hands an older set on incomplete once a newer set is complete") {
    FrameSetAssembler assembler(TEST_CHANNEL_COUNT, TEST_MAX_WAITING_SETS);
    std::vector<frame_set> ready;

    assembler.add(makeFrame(0, 1), ready);
    assembler.add(makeFrame(1, 1), ready);  // channel 2 never delivers tick 1
    addWholeSet(assembler, 2, ready);

    REQUIRE(ready.size() == 2);
    REQUIRE(ready[0].tick == 1);
    REQUIRE(ready[0].frames.size() == 2);
    REQUIRE(ready[1].tick == 2);
    REQUIRE(ready[1].frames.size() == TEST_CHANNEL_COUNT);
    REQUIRE(assembler.get_stats().incompleteTotal == 1);
    REQUIRE(assembler.get_stats().completeTotal == 1);
}

TEST_CASE("FrameSetAssembler counts a frame that arrives after its set was handed on") {
    FrameSetAssembler assembler(TEST_CHANNEL_COUNT, TEST_MAX_WAITING_SETS);
    std::vector<frame_set> ready;

    addWholeSet(assembler, 5, ready);
    ready.clear();
    assembler.add(makeFrame(1, 4), ready);
    assembler.add(makeFrame(1, 5), ready);

    REQUIRE(ready.empty());
    REQUIRE(assembler.get_stats().lateTotal == 2);
}

TEST_CASE("FrameSetAssembler ignores a second frame of the same channel and tick") {
    FrameSetAssembler assembler(TEST_CHANNEL_COUNT, TEST_MAX_WAITING_SETS);
    std::vector<frame_set> ready;

    assembler.add(makeFrame(0, 3), ready);
    assembler.add(makeFrame(0, 3), ready);
    assembler.add(makeFrame(1, 3), ready);

    REQUIRE(ready.empty());
    REQUIRE(assembler.get_stats().duplicateTotal == 1);
}

TEST_CASE("FrameSetAssembler gives the oldest waiting set up when the bound is reached") {
    FrameSetAssembler assembler(TEST_CHANNEL_COUNT, TEST_MAX_WAITING_SETS);
    std::vector<frame_set> ready;

    // channel 0 runs alone: no set ever completes
    assembler.add(makeFrame(0, 10), ready);
    assembler.add(makeFrame(0, 11), ready);
    REQUIRE(ready.empty());
    assembler.add(makeFrame(0, 12), ready);

    REQUIRE(ready.size() == 1);
    REQUIRE(ready[0].tick == 10);
    REQUIRE(assembler.get_stats().incompleteTotal == 1);
}

TEST_CASE("FrameSetAssembler hands everything on at flush, oldest first") {
    FrameSetAssembler assembler(TEST_CHANNEL_COUNT, TEST_MAX_WAITING_SETS);
    std::vector<frame_set> ready;

    assembler.add(makeFrame(0, 21), ready);
    assembler.add(makeFrame(0, 20), ready);
    assembler.flush(ready);

    REQUIRE(ready.size() == 2);
    REQUIRE(ready[0].tick == 20);
    REQUIRE(ready[1].tick == 21);

    ready.clear();
    assembler.flush(ready);
    REQUIRE(ready.empty());
}

TEST_CASE("FrameSetAssembler takes the channel count of each tick from the plan") {
    // four channels up to tick 9, three from tick 10 on, four again from tick 20 on
    ChannelPlan plan(4);
    REQUIRE(plan.change(3, 10));
    REQUIRE(plan.change(4, 20));
    FrameSetAssembler assembler(plan, 4);
    std::vector<frame_set> ready;

    // tick 9: three frames are not a set yet, the fourth completes it
    for (size_t channel = 0; channel < 3; ++channel) {
        assembler.add(makeFrame(channel, 9), ready);
    }
    REQUIRE(ready.empty());
    assembler.add(makeFrame(3, 9), ready);
    REQUIRE(ready.size() == 1);
    ready.clear();

    // tick 10, the boundary: complete with three
    for (size_t channel = 0; channel < 3; ++channel) {
        assembler.add(makeFrame(channel, 10), ready);
    }
    REQUIRE(ready.size() == 1);
    REQUIRE(ready[0].tick == 10);
    REQUIRE(ready[0].frames.size() == 3);
    ready.clear();

    // tick 20: four again
    for (size_t channel = 0; channel < 3; ++channel) {
        assembler.add(makeFrame(channel, 20), ready);
    }
    REQUIRE(ready.empty());
    assembler.add(makeFrame(3, 20), ready);
    REQUIRE(ready.size() == 1);
    REQUIRE(ready[0].frames.size() == 4);

    const frame_set_assembler_stats stats = assembler.get_stats();
    REQUIRE(stats.completeTotal == 3);
    REQUIRE(stats.incompleteTotal == 0);
}

TEST_CASE("FrameSetAssembler counts a set as incomplete by the count of its own tick") {
    ChannelPlan plan(4);
    REQUIRE(plan.change(3, 10));
    FrameSetAssembler assembler(plan, 4);
    std::vector<frame_set> ready;
    // tick 9 has three of its four frames when tick 10 completes with three: 9 goes on incomplete
    for (size_t channel = 0; channel < 3; ++channel) {
        assembler.add(makeFrame(channel, 9), ready);
    }
    for (size_t channel = 0; channel < 3; ++channel) {
        assembler.add(makeFrame(channel, 10), ready);
    }
    REQUIRE(ready.size() == 2);
    REQUIRE(ready[0].tick == 9);
    REQUIRE(ready[1].tick == 10);
    const frame_set_assembler_stats stats = assembler.get_stats();
    REQUIRE(stats.incompleteTotal == 1);
    REQUIRE(stats.completeTotal == 1);
}
