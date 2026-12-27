#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "model/VideoFrame.h"
#include "pipeline/ChannelPlan.h"

struct frame_set_assembler_stats {
    uint64_t completeTotal = 0;    // sets handed on with every channel present
    uint64_t incompleteTotal = 0;  // sets handed on with a channel missing
    uint64_t lateTotal = 0;        // frames that arrived after their set was handed on
    uint64_t duplicateTotal = 0;   // second frame of a channel for the same tick
};

/**
 * @brief groups the frames of all channels by capture tick
 *
 * a set is handed on when its last channel arrives. older sets that are still waiting are then
 * handed on incomplete: every channel has moved past them. the number of waiting sets is bounded,
 * the oldest is handed on incomplete when the bound is reached.
 * pure logic: no clock, no thread, no lock. the encode stage calls it from one thread
 */
class FrameSetAssembler {
public:
    FrameSetAssembler(size_t channelCount, size_t maxWaitingSets);
    /**
     * @param plan answers how many channels a tick has (design 4.22). must outlive this object
     */
    FrameSetAssembler(const ChannelPlan& plan, size_t maxWaitingSets);

    /**
     * @param ready sets that are finished by this frame are appended in tick order
     */
    void add(video_frame frame, std::vector<frame_set>& ready);

    /**
     * @brief hands on everything that is still waiting, used at shutdown
     */
    void flush(std::vector<frame_set>& ready);

    frame_set_assembler_stats get_stats() const;

private:
    void release(std::map<uint64_t, frame_set>::iterator last, std::vector<frame_set>& ready);

    size_t get_expected_count(uint64_t tick) const;

    size_t _channelCount;
    const ChannelPlan* _plan;  // not owned. nullptr: the count is _channelCount for every tick
    size_t _maxWaitingSets;
    std::map<uint64_t, frame_set> _waiting;  // bounded by _maxWaitingSets in add()
    uint64_t _floorTick;                     // ticks below this have been handed on
    frame_set_assembler_stats _stats;
};
