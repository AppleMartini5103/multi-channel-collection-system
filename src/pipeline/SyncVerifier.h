#pragma once

#include <chrono>
#include <cstddef>

#include "model/VideoFrame.h"

/**
 * @brief judges whether the frames of one capture tick are synchronized
 *
 * a set is locked when every expected channel is present, all frames carry the tick of
 * the set, and latest timestamp - earliest timestamp <= tolerance (assignment 3.2).
 * only locked sets go on to encoding (assignment 3.3: verify the timestamps, then encode).
 * pure logic: no clock, no thread, no lock. the owning stage calls it from one thread
 */
class SyncVerifier {
public:
    explicit SyncVerifier(std::chrono::nanoseconds tolerance);

    /**
     * @param set frames collected for one tick
     * @param expectedChannels number of channels that must be present
     * @return verdict and the measured offset. the offset is 0 unless the set is complete
     */
    sync_result verify(const frame_set& set, size_t expectedChannels);

    sync_stats get_stats() const;

    std::chrono::nanoseconds get_tolerance() const;

private:
    sync_result judge(const frame_set& set, size_t expectedChannels) const;

    std::chrono::nanoseconds _tolerance;
    sync_stats _stats;
};
