#include "pipeline/ChannelPlan.h"

#include <algorithm>

namespace {

// changes remembered (design 4.22). a tick older than all of them has been handled long ago
constexpr size_t MAX_STEPS = 8;

}  // namespace

ChannelPlan::ChannelPlan(size_t initialCount) {
    step first;
    first.count = initialCount;
    _steps.push_back(first);
}

bool ChannelPlan::change(size_t count, uint64_t fromTick) {
    const std::lock_guard<std::mutex> lock(_mutex);
    if (fromTick <= _steps.back().fromTick) {
        return false;
    }
    append(count, fromTick);
    return true;
}

uint64_t ChannelPlan::changeFrom(size_t count, uint64_t earliestTick) {
    const std::lock_guard<std::mutex> lock(_mutex);
    const uint64_t fromTick = std::max(earliestTick, _steps.back().fromTick + 1);
    append(count, fromTick);
    return fromTick;
}

void ChannelPlan::append(size_t count, uint64_t fromTick) {
    step next;
    next.fromTick = fromTick;
    next.count = count;
    _steps.push_back(next);
    if (_steps.size() > MAX_STEPS) {
        _steps.erase(_steps.begin());
    }
}

size_t ChannelPlan::get_count_at(uint64_t tick) const {
    const std::lock_guard<std::mutex> lock(_mutex);
    // newest first: the stages ask for recent ticks
    for (auto item = _steps.rbegin(); item != _steps.rend(); ++item) {
        if (tick >= item->fromTick) {
            return item->count;
        }
    }
    return _steps.front().count;
}

size_t ChannelPlan::get_latest_count() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _steps.back().count;
}
