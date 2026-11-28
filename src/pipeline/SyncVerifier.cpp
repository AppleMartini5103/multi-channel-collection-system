#include "pipeline/SyncVerifier.h"

#include <algorithm>
#include <vector>

SyncVerifier::SyncVerifier(std::chrono::nanoseconds tolerance)
    : _tolerance(tolerance) {
}

sync_result SyncVerifier::verify(const frame_set& set, size_t expectedChannels) {
    const sync_result result = judge(set, expectedChannels);
    _stats.verifiedTotal += 1;
    _stats.lastOffset = result.maxOffset;
    _stats.lastLocked = result.verdict == sync_verdict::locked;
    if (_stats.lastLocked) {
        _stats.lockedTotal += 1;
    } else {
        _stats.rejectedTotal += 1;
    }
    _stats.worstOffset = std::max(_stats.worstOffset, result.maxOffset);
    return result;
}

sync_stats SyncVerifier::get_stats() const {
    return _stats;
}

std::chrono::nanoseconds SyncVerifier::get_tolerance() const {
    return _tolerance;
}

sync_result SyncVerifier::judge(const frame_set& set, size_t expectedChannels) const {
    sync_result result;
    if (expectedChannels == 0 || set.frames.size() != expectedChannels) {
        result.verdict = sync_verdict::incomplete_set;
        return result;
    }
    // each channel index below expectedChannels must appear exactly once
    std::vector<bool> seen(expectedChannels, false);
    for (const video_frame& frame : set.frames) {
        if (frame.channel >= expectedChannels || seen[frame.channel]) {
            result.verdict = sync_verdict::incomplete_set;
            return result;
        }
        seen[frame.channel] = true;
        if (frame.tick != set.tick) {
            result.verdict = sync_verdict::tick_mismatch;
            return result;
        }
    }
    const auto bounds = std::minmax_element(set.frames.begin(), set.frames.end(),
                                            [](const video_frame& left, const video_frame& right) {
                                                return left.timestamp < right.timestamp;
                                            });
    result.maxOffset =
        std::chrono::duration_cast<std::chrono::nanoseconds>(bounds.second->timestamp - bounds.first->timestamp);
    result.verdict = result.maxOffset <= _tolerance ? sync_verdict::locked : sync_verdict::offset_exceeded;
    return result;
}
