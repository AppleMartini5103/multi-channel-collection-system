#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "core/BoundedQueue.h"

struct stage_queue_stats {
    uint64_t pushedTotal = 0;
    uint64_t poppedTotal = 0;
    uint64_t droppedTotal = 0;
    uint64_t rejectedTotal = 0;
    size_t size = 0;
    size_t highWater = 0;
};

template <typename T>
struct stage_push_outcome {
    push_result result = push_result::rejected;
    std::optional<T> evicted;  // the oldest item, when it was dropped to make room
};

/**
 * @brief producer-consumer queue between two pipeline stages
 *
 * thread-safe. every implementation has a ceiling.
 * push() never waits for room. on overflow the oldest item is handed back to the caller,
 * which records it, so nothing is dropped silently.
 * a producer that has no deadline of its own, as a stage that empties itself at the end of a
 * run, may ask for room first with waitForRoom().
 * after close() the remaining items can still be popped, then popWait() returns nullopt
 */
template <typename T>
class IStageQueue {
public:
    virtual ~IStageQueue() = default;

    virtual stage_push_outcome<T> push(T item) = 0;

    /**
     * @brief block until an item arrives or the queue is closed and empty
     * @return nullopt only when the queue is closed and drained
     */
    virtual std::optional<T> popWait() = 0;

    virtual std::optional<T> tryPop() = 0;

    /**
     * @brief block until the queue has room for one more item, at most for the given time
     * @return true when there is room. false when the time ran out or the queue was closed
     */
    virtual bool waitForRoom(std::chrono::milliseconds limit) = 0;

    virtual void close() = 0;
    virtual bool isClosed() const = 0;
    virtual stage_queue_stats get_stats() const = 0;
    virtual size_t get_capacity() const = 0;
};
