#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

/**
 * @brief how many channels the pipeline has at each capture tick (design 4.22)
 *
 * the channel count changes while the pipeline runs. every thread asks with the tick it is
 * working on, not with the present moment: a tick travels with its frames through the queues, so
 * the same tick is handled with the same count everywhere, however far a stage is behind.
 * every method is safe from any thread. the lock is held for a few instructions only
 */
class ChannelPlan {
public:
    explicit ChannelPlan(size_t initialCount);

    /**
     * @brief from this tick on the pipeline has this many channels
     * @return false when the tick is not after the tick of the change before it: changes are
     *         recorded in rising tick order
     */
    bool change(size_t count, uint64_t fromTick);

    /**
     * @brief like change(), at earliestTick or one tick after the change before it, whichever is later
     * @return the tick the new count applies from
     */
    uint64_t changeFrom(size_t count, uint64_t earliestTick);

    /**
     * @return the count that applies to the tick. a tick older than every remembered change
     *         answers the oldest count still remembered
     */
    size_t get_count_at(uint64_t tick) const;

    /**
     * @return the count after the latest change, whether its tick has come or not
     */
    size_t get_latest_count() const;

private:
    struct step {
        uint64_t fromTick = 0;
        size_t count = 0;
    };

    // called with _mutex held
    void append(size_t count, uint64_t fromTick);

    mutable std::mutex _mutex;
    std::vector<step> _steps;  // guarded by _mutex. in rising tick order, bounded (P5), never empty
};
