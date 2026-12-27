#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>
#include <utility>

#include "core/BoundedQueue.h"
#include "pipeline/IStageQueue.h"

/**
 * @brief stage queue without a mutex: the linked queue of Michael and Scott over a fixed set of nodes
 *
 * lock-free: whichever thread is stopped, one of the others finishes its push or pop in a bounded
 * number of steps. it is not wait-free: a single thread can lose the race again and again.
 * head, tail, the links and the list of spare nodes hold a node number and a generation count in
 * one 64 bit value changed by compare_exchange; the count keeps a node that was taken out and put
 * back from passing for the node it was before.
 * the items live on the heap and the nodes carry their addresses, so a thread that reads a node
 * another thread is reusing reads an address it then throws away, never half an item.
 * an empty queue is looked at again every millisecond (user decision 2026-12-27): there is no
 * condition variable to sleep on. the contract is that of IStageQueue. while several producers
 * push at once the size may pass the ceiling by their number for a moment
 */
template <typename T>
class LockFreeStageQueue : public IStageQueue<T> {
public:
    LockFreeStageQueue(size_t capacity, overflow_policy policy)
        : _capacity(clampCapacity(capacity))
        , _policy(policy)
        , _nodeCount(_capacity + SPARE_NODES + 1)
        , _nodes(std::make_unique<node[]>(_nodeCount))
        , _head(pack(0, 0))
        , _tail(pack(0, 0))
        , _spare(pack(NO_NODE, 0))
        , _size(0)
        , _highWater(0)
        , _pushing(0)
        , _closed(false)
        , _pushedTotal(0)
        , _poppedTotal(0)
        , _droppedTotal(0)
        , _rejectedTotal(0) {
        // node 0 starts as the empty queue's placeholder; the rest are spare
        _nodes[0].next.store(pack(NO_NODE, 0));
        for (size_t index = _nodeCount - 1; index >= 1; --index) {
            releaseNode(static_cast<uint32_t>(index));
        }
    }

    ~LockFreeStageQueue() override {
        // the items still queued are owned here
        while (takeOldest()) {
        }
    }

    LockFreeStageQueue(const LockFreeStageQueue&) = delete;
    LockFreeStageQueue& operator=(const LockFreeStageQueue&) = delete;

    stage_push_outcome<T> push(T item) override {
        stage_push_outcome<T> outcome;
        // counted before the closed flag is read: a consumer that sees the queue closed, nobody
        // pushing and nothing queued can be sure that no item is still on its way
        const PushingMark mark(_pushing);
        if (_closed.load()) {
            _rejectedTotal.fetch_add(1);
            return outcome;
        }
        std::unique_ptr<T> holder = std::make_unique<T>(std::move(item));

        const size_t sizeAfter = _size.fetch_add(1) + 1;
        bool dropped = false;
        if (sizeAfter > _capacity) {
            if (_policy == overflow_policy::reject) {
                _size.fetch_sub(1);
                _rejectedTotal.fetch_add(1);
                return outcome;
            }
            // nothing to take when the consumer made room in between: then the item just fits
            const std::unique_ptr<T> oldest = takeOldest();
            if (oldest) {
                _size.fetch_sub(1);
                _droppedTotal.fetch_add(1);
                outcome.evicted.emplace(std::move(*oldest));
                dropped = true;
            }
        }

        const uint32_t index = acquireNode();
        if (index == NO_NODE) {
            // more producers at once than spare nodes: the new item is refused and counted
            _size.fetch_sub(1);
            _rejectedTotal.fetch_add(1);
            return outcome;
        }
        // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks) the queue owns the item until takeOldest()
        append(index, holder.release());
        _pushedTotal.fetch_add(1);
        raiseHighWater(sizeAfter > _capacity ? _capacity : sizeAfter);
        outcome.result = dropped ? push_result::dropped_oldest : push_result::accepted;
        return outcome;
    }

    std::optional<T> popWait() override {
        while (true) {
            std::optional<T> item = tryPop();
            if (item.has_value()) {
                return item;
            }
            if (_closed.load() && _pushing.load() == 0) {
                // closed and nobody pushing: what is queued now is all there will ever be
                return tryPop();
            }
            std::this_thread::sleep_for(POLL_PERIOD);
        }
    }

    std::optional<T> tryPop() override {
        const std::unique_ptr<T> oldest = takeOldest();
        if (!oldest) {
            return std::nullopt;
        }
        _size.fetch_sub(1);
        _poppedTotal.fetch_add(1);
        return std::optional<T>(std::move(*oldest));
    }

    bool waitForRoom(std::chrono::milliseconds limit) override {
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + limit;
        while (true) {
            if (_closed.load()) {
                return false;
            }
            if (_size.load() < _capacity) {
                return true;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return false;
            }
            std::this_thread::sleep_for(POLL_PERIOD);
        }
    }

    void close() override {
        _closed.store(true);
    }

    bool isClosed() const override {
        return _closed.load();
    }

    stage_queue_stats get_stats() const override {
        stage_queue_stats snapshot;
        snapshot.pushedTotal = _pushedTotal.load();
        snapshot.poppedTotal = _poppedTotal.load();
        snapshot.droppedTotal = _droppedTotal.load();
        snapshot.rejectedTotal = _rejectedTotal.load();
        snapshot.size = _size.load();
        snapshot.highWater = _highWater.load();
        return snapshot;
    }

    size_t get_capacity() const override {
        return _capacity;
    }

private:
    // how often an empty or a full queue is looked at again. user decision 2026-12-27
    static constexpr std::chrono::milliseconds POLL_PERIOD{1};
    // nodes beyond the ceiling, for producers that push at the same moment. chosen by the
    // implementation: the pipeline has at most four producers on one queue
    static constexpr size_t SPARE_NODES = 16;
    // a node number is 32 bits wide; this keeps every number below NO_NODE
    static constexpr size_t MAX_CAPACITY = size_t{1} << 24U;
    static constexpr uint32_t NO_NODE = 0xFFFFFFFFU;
    static constexpr unsigned COUNT_SHIFT = 32U;

    static_assert(std::atomic<uint64_t>::is_always_lock_free, "the queue needs lock-free 64 bit atomics");

    struct node {
        std::atomic<uint64_t> next{0};       // node number and generation count
        std::atomic<uint32_t> spareNext{0};  // the next spare node, while this one is spare
        std::atomic<T*> value{nullptr};      // owned by the queue from append() to takeOldest()
    };

    // raises the number of producers inside push() for the life of the object
    class PushingMark {
    public:
        explicit PushingMark(std::atomic<size_t>& count)
            : _count(count) {
            _count.fetch_add(1);
        }
        ~PushingMark() {
            _count.fetch_sub(1);
        }
        PushingMark(const PushingMark&) = delete;
        PushingMark& operator=(const PushingMark&) = delete;

    private:
        std::atomic<size_t>& _count;
    };

    static size_t clampCapacity(size_t capacity) {
        if (capacity == 0) {
            return 1;
        }
        return capacity > MAX_CAPACITY ? MAX_CAPACITY : capacity;
    }

    static uint64_t pack(uint32_t index, uint32_t count) {
        return (static_cast<uint64_t>(count) << COUNT_SHIFT) | index;
    }

    static uint32_t indexOf(uint64_t link) {
        return static_cast<uint32_t>(link);
    }

    static uint32_t countOf(uint64_t link) {
        return static_cast<uint32_t>(link >> COUNT_SHIFT);
    }

    // spare nodes: a stack
    uint32_t acquireNode() {
        uint64_t top = _spare.load();
        while (true) {
            const uint32_t index = indexOf(top);
            if (index == NO_NODE) {
                return NO_NODE;
            }
            const uint32_t below = _nodes[index].spareNext.load();
            if (_spare.compare_exchange_weak(top, pack(below, countOf(top) + 1))) {
                return index;
            }
        }
    }

    void releaseNode(uint32_t index) {
        uint64_t top = _spare.load();
        while (true) {
            _nodes[index].spareNext.store(indexOf(top));
            if (_spare.compare_exchange_weak(top, pack(index, countOf(top) + 1))) {
                return;
            }
        }
    }

    // queue
    void append(uint32_t index, T* value) {
        node& added = _nodes[index];
        added.value.store(value);
        added.next.store(pack(NO_NODE, countOf(added.next.load()) + 1));
        while (true) {
            uint64_t tail = _tail.load();
            node& last = _nodes[indexOf(tail)];
            uint64_t next = last.next.load();
            if (tail != _tail.load()) {
                continue;
            }
            if (indexOf(next) != NO_NODE) {
                // another producer linked its node and has not moved the tail yet: help it
                _tail.compare_exchange_strong(tail, pack(indexOf(next), countOf(tail) + 1));
                continue;
            }
            if (last.next.compare_exchange_weak(next, pack(index, countOf(next) + 1))) {
                _tail.compare_exchange_strong(tail, pack(index, countOf(tail) + 1));
                return;
            }
        }
    }

    // the oldest item, or nothing when the queue is empty. does not touch the counters
    std::unique_ptr<T> takeOldest() {
        while (true) {
            uint64_t head = _head.load();
            uint64_t tail = _tail.load();
            const uint64_t next = _nodes[indexOf(head)].next.load();
            if (head != _head.load()) {
                continue;
            }
            if (indexOf(next) == NO_NODE) {
                return nullptr;
            }
            if (indexOf(head) == indexOf(tail)) {
                // a node is linked behind the tail: move the tail before taking it
                _tail.compare_exchange_strong(tail, pack(indexOf(next), countOf(tail) + 1));
                continue;
            }
            // read before the head moves: afterwards another thread may reuse the node
            T* value = _nodes[indexOf(next)].value.load();
            if (_head.compare_exchange_weak(head, pack(indexOf(next), countOf(head) + 1))) {
                releaseNode(indexOf(head));
                return std::unique_ptr<T>(value);
            }
        }
    }

    void raiseHighWater(size_t size) {
        size_t seen = _highWater.load();
        while (size > seen && !_highWater.compare_exchange_weak(seen, size)) {
        }
    }

    const size_t _capacity;
    const overflow_policy _policy;
    const size_t _nodeCount;
    const std::unique_ptr<node[]> _nodes;  // fixed for the life of the queue
    std::atomic<uint64_t> _head;           // the placeholder node in front of the oldest item
    std::atomic<uint64_t> _tail;           // the newest node, or the one before it for a moment
    std::atomic<uint64_t> _spare;          // top of the stack of spare nodes
    std::atomic<size_t> _size;             // items queued, counted before the node is linked
    std::atomic<size_t> _highWater;
    std::atomic<size_t> _pushing;  // producers inside push()
    std::atomic<bool> _closed;
    std::atomic<uint64_t> _pushedTotal;
    std::atomic<uint64_t> _poppedTotal;
    std::atomic<uint64_t> _droppedTotal;
    std::atomic<uint64_t> _rejectedTotal;
};
