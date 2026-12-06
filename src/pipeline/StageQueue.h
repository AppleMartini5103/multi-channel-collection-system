#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>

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
 * thread-safe: std::mutex + std::condition_variable. every instance has a ceiling.
 * push() never blocks the producer. on overflow the oldest item is handed back to the
 * caller, which records it, so nothing is dropped silently.
 * a producer that has no deadline of its own, as a stage that empties itself at the end of a
 * run, may ask for room first with waitForRoom().
 * after close() the remaining items can still be popped, then popWait() returns nullopt
 */
template <typename T>
class StageQueue {
public:
    StageQueue(size_t capacity, overflow_policy policy)
        : _capacity(capacity == 0 ? 1 : capacity)
        , _policy(policy) {
    }

    StageQueue(const StageQueue&) = delete;
    StageQueue& operator=(const StageQueue&) = delete;

    stage_push_outcome<T> push(T item) {
        stage_push_outcome<T> outcome;
        {
            const std::lock_guard<std::mutex> lock(_mutex);
            if (_closed) {
                _stats.rejectedTotal += 1;
                return outcome;
            }
            if (_items.size() >= _capacity) {
                if (_policy == overflow_policy::reject) {
                    _stats.rejectedTotal += 1;
                    return outcome;
                }
                outcome.evicted = std::move(_items.front());
                _items.pop_front();
                _stats.droppedTotal += 1;
                outcome.result = push_result::dropped_oldest;
            } else {
                outcome.result = push_result::accepted;
            }
            _items.push_back(std::move(item));
            _stats.pushedTotal += 1;
            if (_items.size() > _stats.highWater) {
                _stats.highWater = _items.size();
            }
        }
        _notEmpty.notify_one();
        return outcome;
    }

    /**
     * @brief block until an item arrives or the queue is closed and empty
     * @return nullopt only when the queue is closed and drained
     */
    std::optional<T> popWait() {
        std::optional<T> item;
        {
            std::unique_lock<std::mutex> lock(_mutex);
            _notEmpty.wait(lock, [this]() {
                return _closed || !_items.empty();
            });
            item = popLocked();
        }
        _notFull.notify_one();
        return item;
    }

    std::optional<T> tryPop() {
        std::optional<T> item;
        {
            const std::lock_guard<std::mutex> lock(_mutex);
            item = popLocked();
        }
        _notFull.notify_one();
        return item;
    }

    /**
     * @brief block until the queue has room for one more item, at most for the given time
     * @return true when there is room. false when the time ran out or the queue was closed
     */
    bool waitForRoom(std::chrono::milliseconds limit) {
        std::unique_lock<std::mutex> lock(_mutex);
        _notFull.wait_for(lock, limit, [this]() {
            return _closed || _items.size() < _capacity;
        });
        return !_closed && _items.size() < _capacity;
    }

    // the flag is changed under the mutex: otherwise a waiter can miss the wakeup and never return
    void close() {
        {
            const std::lock_guard<std::mutex> lock(_mutex);
            _closed = true;
        }
        _notEmpty.notify_all();
        _notFull.notify_all();
    }

    bool isClosed() const {
        const std::lock_guard<std::mutex> lock(_mutex);
        return _closed;
    }

    stage_queue_stats get_stats() const {
        const std::lock_guard<std::mutex> lock(_mutex);
        stage_queue_stats snapshot = _stats;
        snapshot.size = _items.size();
        return snapshot;
    }

    size_t get_capacity() const {
        return _capacity;
    }

private:
    // caller holds _mutex
    std::optional<T> popLocked() {
        if (_items.empty()) {
            return std::nullopt;
        }
        T item = std::move(_items.front());
        _items.pop_front();
        _stats.poppedTotal += 1;
        return item;
    }

    const size_t _capacity;
    const overflow_policy _policy;
    mutable std::mutex _mutex;
    std::condition_variable _notEmpty;
    std::condition_variable _notFull;
    std::deque<T> _items;      // guarded by _mutex. bounded by _capacity in push()
    stage_queue_stats _stats;  // guarded by _mutex
    bool _closed = false;      // guarded by _mutex
};
