#include "pipeline/FrameSetAssembler.h"

#include <iterator>
#include <utility>

FrameSetAssembler::FrameSetAssembler(size_t channelCount, size_t maxWaitingSets)
    : _channelCount(channelCount)
    , _plan(nullptr)
    , _maxWaitingSets(maxWaitingSets == 0 ? 1 : maxWaitingSets)
    , _floorTick(0) {
}

FrameSetAssembler::FrameSetAssembler(const ChannelPlan& plan, size_t maxWaitingSets)
    : _channelCount(plan.get_count_at(0))
    , _plan(&plan)
    , _maxWaitingSets(maxWaitingSets == 0 ? 1 : maxWaitingSets)
    , _floorTick(0) {
}

void FrameSetAssembler::add(video_frame frame, std::vector<frame_set>& ready) {
    if (frame.tick < _floorTick) {
        _stats.lateTotal += 1;
        return;
    }
    const uint64_t tick = frame.tick;
    const auto inserted = _waiting.try_emplace(tick);
    frame_set& set = inserted.first->second;
    set.tick = tick;
    for (const video_frame& present : set.frames) {
        if (present.channel == frame.channel) {
            _stats.duplicateTotal += 1;
            return;
        }
    }
    set.frames.push_back(std::move(frame));

    if (set.frames.size() >= get_expected_count(tick)) {
        release(inserted.first, ready);
    }
    while (_waiting.size() > _maxWaitingSets) {
        release(_waiting.begin(), ready);
    }
}

void FrameSetAssembler::flush(std::vector<frame_set>& ready) {
    if (!_waiting.empty()) {
        release(std::prev(_waiting.end()), ready);
    }
}

frame_set_assembler_stats FrameSetAssembler::get_stats() const {
    return _stats;
}

// hands on every waiting set up to and including last, oldest first
void FrameSetAssembler::release(std::map<uint64_t, frame_set>::iterator last, std::vector<frame_set>& ready) {
    const auto end = std::next(last);
    for (auto item = _waiting.begin(); item != end; ++item) {
        if (item->second.frames.size() >= get_expected_count(item->first)) {
            _stats.completeTotal += 1;
        } else {
            _stats.incompleteTotal += 1;
        }
        _floorTick = item->first + 1;
        ready.push_back(std::move(item->second));
    }
    _waiting.erase(_waiting.begin(), end);
}

size_t FrameSetAssembler::get_expected_count(uint64_t tick) const {
    return _plan != nullptr ? _plan->get_count_at(tick) : _channelCount;
}
