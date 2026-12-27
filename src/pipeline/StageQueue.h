#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <optional>
#include <utility>

#include "core/BoundedQueue.h"
#include "pipeline/IStageQueue.h"

/**
 * @brief stage queue built on std::mutex and std::condition_variable
 *
 * the queue the assignment asks for, and the default. a consumer on an empty queue sleeps on
 * the condition variable. the contract is that of IStageQueue
 */
template <typename T>
class StageQueue : public IStageQueue<T> {
public:
    StageQueue(size_t capacity, overflow_policy policy)
        : _capacity(capacity == 0 ? 1 : capacity)
        , _policy(policy) {
    }

    StageQueue(const StageQueue&) = delete;
    StageQueue& operator=(const StageQueue&) = delete;

    stage_push_outcome<T> push(T item) override {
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

    std::optional<T> popWait() override {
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

    std::optional<T> tryPop() override {
        std::optional<T> item;
        {
            const std::lock_guard<std::mutex> lock(_mutex);
            item = popLocked();
        }
        _notFull.notify_one();
        return item;
    }

    bool waitForRoom(std::chrono::milliseconds limit) override {
        std::unique_lock<std::mutex> lock(_mutex);
        _notFull.wait_for(lock, limit, [this]() {
            return _closed || _items.size() < _capacity;
        });
        return !_closed && _items.size() < _capacity;
    }

    // the flag is changed under the mutex: otherwise a waiter can miss the wakeup and never return
    void close() override {
        {
            const std::lock_guard<std::mutex> lock(_mutex);
            _closed = true;
        }
        _notEmpty.notify_all();
        _notFull.notify_all();
    }

    bool isClosed() const override {
        const std::lock_guard<std::mutex> lock(_mutex);
        return _closed;
    }

    stage_queue_stats get_stats() const override {
        const std::lock_guard<std::mutex> lock(_mutex);
        stage_queue_stats snapshot = _stats;
        snapshot.size = _items.size();
        return snapshot;
    }

    size_t get_capacity() const override {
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
