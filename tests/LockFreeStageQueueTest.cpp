#include <cstdint>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "pipeline/LockFreeStageQueue.h"

namespace {

// counts the objects alive, to see that the queue gives back every item it was handed
class Counted {
public:
    explicit Counted(std::atomic<int>& alive)
        : _alive(&alive) {
        _alive->fetch_add(1);
    }
    Counted(Counted&& other) noexcept
        : _alive(other._alive) {
        _alive->fetch_add(1);
    }
    Counted& operator=(Counted&&) = delete;
    Counted(const Counted&) = delete;
    Counted& operator=(const Counted&) = delete;
    ~Counted() {
        _alive->fetch_sub(1);
    }

private:
    std::atomic<int>* _alive;
};

}  // namespace

TEST_CASE("LockFreeStageQueue gives the items back in the order they came") {
    LockFreeStageQueue<int> queue(4, overflow_policy::drop_oldest);
    REQUIRE(queue.push(1).result == push_result::accepted);
    REQUIRE(queue.push(2).result == push_result::accepted);
    REQUIRE(queue.push(3).result == push_result::accepted);

    REQUIRE(queue.tryPop() == 1);
    REQUIRE(queue.tryPop() == 2);
    REQUIRE(queue.tryPop() == 3);
    REQUIRE_FALSE(queue.tryPop().has_value());
}

TEST_CASE("LockFreeStageQueue hands the evicted item back when the oldest is dropped") {
    LockFreeStageQueue<int> queue(2, overflow_policy::drop_oldest);
    REQUIRE(queue.push(1).result == push_result::accepted);
    REQUIRE(queue.push(2).result == push_result::accepted);

    const stage_push_outcome<int> outcome = queue.push(3);
    REQUIRE(outcome.result == push_result::dropped_oldest);
    REQUIRE(outcome.evicted == 1);

    const stage_queue_stats stats = queue.get_stats();
    REQUIRE(stats.droppedTotal == 1);
    REQUIRE(stats.pushedTotal == 3);
    REQUIRE(stats.poppedTotal == 0);
    REQUIRE(stats.size == 2);
    REQUIRE(stats.highWater == 2);
    REQUIRE(queue.tryPop() == 2);
    REQUIRE(queue.tryPop() == 3);
}

TEST_CASE("LockFreeStageQueue rejects at the ceiling when the policy is reject") {
    LockFreeStageQueue<int> queue(1, overflow_policy::reject);
    queue.push(1);
    const stage_push_outcome<int> outcome = queue.push(2);
    REQUIRE(outcome.result == push_result::rejected);
    REQUIRE_FALSE(outcome.evicted.has_value());
    REQUIRE(queue.get_stats().rejectedTotal == 1);
    REQUIRE(queue.get_stats().size == 1);
    REQUIRE(queue.tryPop() == 1);
    // the refused item left no trace: the next one is taken
    REQUIRE(queue.push(3).result == push_result::accepted);
}

TEST_CASE("LockFreeStageQueue treats a ceiling of zero as one") {
    LockFreeStageQueue<int> queue(0, overflow_policy::drop_oldest);
    REQUIRE(queue.get_capacity() == 1);
    REQUIRE(queue.push(1).result == push_result::accepted);
    REQUIRE(queue.push(2).evicted == 1);
}

TEST_CASE("LockFreeStageQueue reuses its nodes over many more items than the ceiling") {
    constexpr int ROUNDS = 10000;
    LockFreeStageQueue<int> queue(3, overflow_policy::reject);
    for (int value = 0; value < ROUNDS; ++value) {
        REQUIRE(queue.push(value).result == push_result::accepted);
        REQUIRE(queue.push(-value).result == push_result::accepted);
        REQUIRE(queue.tryPop() == value);
        REQUIRE(queue.tryPop() == -value);
    }
    const stage_queue_stats stats = queue.get_stats();
    REQUIRE(stats.pushedTotal == 2 * ROUNDS);
    REQUIRE(stats.poppedTotal == 2 * ROUNDS);
    REQUIRE(stats.rejectedTotal == 0);
    REQUIRE(stats.size == 0);
    REQUIRE(stats.highWater == 2);
}

TEST_CASE("LockFreeStageQueue carries items that can only be moved") {
    LockFreeStageQueue<std::unique_ptr<int>> queue(1, overflow_policy::drop_oldest);
    queue.push(std::make_unique<int>(7));
    stage_push_outcome<std::unique_ptr<int>> outcome = queue.push(std::make_unique<int>(8));
    REQUIRE(outcome.evicted.has_value());
    REQUIRE(**outcome.evicted == 7);

    std::optional<std::unique_ptr<int>> item = queue.tryPop();
    REQUIRE(item.has_value());
    REQUIRE(**item == 8);
}

TEST_CASE("LockFreeStageQueue releases what is still queued when it is destroyed") {
    std::atomic<int> alive{0};
    {
        LockFreeStageQueue<Counted> queue(4, overflow_policy::drop_oldest);
        queue.push(Counted(alive));
        queue.push(Counted(alive));
        queue.push(Counted(alive));
        queue.tryPop();
        REQUIRE(alive == 2);
    }
    REQUIRE(alive == 0);
}

TEST_CASE("LockFreeStageQueue releases the items it refuses and the items it evicts") {
    std::atomic<int> alive{0};
    LockFreeStageQueue<Counted> rejecting(1, overflow_policy::reject);
    rejecting.push(Counted(alive));
    rejecting.push(Counted(alive));
    REQUIRE(alive == 1);

    LockFreeStageQueue<Counted> dropping(1, overflow_policy::drop_oldest);
    dropping.push(Counted(alive));
    {
        const stage_push_outcome<Counted> outcome = dropping.push(Counted(alive));
        REQUIRE(outcome.evicted.has_value());
        REQUIRE(alive == 3);
    }
    REQUIRE(alive == 2);
}

TEST_CASE("LockFreeStageQueue keeps the remaining items after close and then reports the end") {
    LockFreeStageQueue<int> queue(4, overflow_policy::drop_oldest);
    queue.push(1);
    queue.push(2);
    queue.close();

    REQUIRE(queue.isClosed());
    REQUIRE(queue.push(3).result == push_result::rejected);
    REQUIRE(queue.get_stats().rejectedTotal == 1);
    REQUIRE(queue.popWait() == 1);
    REQUIRE(queue.popWait() == 2);
    REQUIRE_FALSE(queue.popWait().has_value());
    // the end is reported every time it is asked for
    REQUIRE_FALSE(queue.popWait().has_value());
}

TEST_CASE("LockFreeStageQueue close ends the wait of a consumer on an empty queue") {
    LockFreeStageQueue<int> queue(4, overflow_policy::drop_oldest);
    std::promise<void> started;
    std::future<bool> ended = std::async(std::launch::async, [&queue, &started]() {
        started.set_value();
        return queue.popWait().has_value();
    });
    started.get_future().wait();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    queue.close();
    REQUIRE(ended.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    REQUIRE_FALSE(ended.get());
}

TEST_CASE("LockFreeStageQueue hands a waiting consumer the item that arrives later") {
    LockFreeStageQueue<int> queue(4, overflow_policy::drop_oldest);
    std::future<std::optional<int>> taken = std::async(std::launch::async, [&queue]() {
        return queue.popWait();
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    queue.push(5);
    REQUIRE(taken.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
    REQUIRE(taken.get() == 5);
}

TEST_CASE("LockFreeStageQueue tells at once that there is room when it is not full") {
    LockFreeStageQueue<int> queue(2, overflow_policy::drop_oldest);
    queue.push(1);
    REQUIRE(queue.waitForRoom(std::chrono::milliseconds(0)));
}

TEST_CASE("LockFreeStageQueue gives up waiting for room when nothing is taken out") {
    constexpr std::chrono::milliseconds LIMIT(50);
    LockFreeStageQueue<int> queue(1, overflow_policy::drop_oldest);
    queue.push(1);
    const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
    REQUIRE_FALSE(queue.waitForRoom(LIMIT));
    REQUIRE(std::chrono::steady_clock::now() - before >= LIMIT);
    // the wait changed nothing
    REQUIRE(queue.get_stats().size == 1);
    REQUIRE(queue.get_stats().droppedTotal == 0);
}

TEST_CASE("LockFreeStageQueue ends the wait for room when the consumer takes an item") {
    constexpr std::chrono::seconds LIMIT(10);
    LockFreeStageQueue<int> queue(1, overflow_policy::drop_oldest);
    queue.push(1);
    std::thread consumer([&queue]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        queue.tryPop();
    });
    const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
    const bool room = queue.waitForRoom(LIMIT);
    const std::chrono::steady_clock::duration waited = std::chrono::steady_clock::now() - before;
    consumer.join();
    REQUIRE(room);
    REQUIRE(waited < LIMIT);
    REQUIRE(queue.push(2).result == push_result::accepted);
}

TEST_CASE("LockFreeStageQueue ends the wait for room without room when it is closed") {
    constexpr std::chrono::seconds LIMIT(10);
    LockFreeStageQueue<int> queue(1, overflow_policy::drop_oldest);
    queue.push(1);
    std::thread closer([&queue]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        queue.close();
    });
    const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
    const bool room = queue.waitForRoom(LIMIT);
    const std::chrono::steady_clock::duration waited = std::chrono::steady_clock::now() - before;
    closer.join();
    REQUIRE_FALSE(room);
    REQUIRE(waited < LIMIT);
}

TEST_CASE("LockFreeStageQueue has no room once it is closed, even when it is empty") {
    LockFreeStageQueue<int> queue(2, overflow_policy::drop_oldest);
    queue.close();
    REQUIRE_FALSE(queue.waitForRoom(std::chrono::milliseconds(0)));
}

namespace {

constexpr int PRODUCER_COUNT = 4;
constexpr int ITEMS_PER_PRODUCER = 20000;
// more producers than the queue has spare nodes
constexpr int CROWD_COUNT = 32;
constexpr int ITEMS_PER_CROWD_PRODUCER = 2000;

// an item that tells who made it and in which order
struct tagged_item {
    int producer = 0;
    int sequence = 0;
};

// one mark for each item of each producer: set once, by whoever ends up holding the item
class SeenMarks {
public:
    SeenMarks(int producers, int itemsPerProducer)
        : _itemsPerProducer(itemsPerProducer)
        , _marks(static_cast<size_t>(producers) * static_cast<size_t>(itemsPerProducer)) {
        for (std::atomic<int>& mark : _marks) {
            mark.store(0);
        }
    }

    void mark(const tagged_item& item) {
        _marks[static_cast<size_t>(item.producer) * static_cast<size_t>(_itemsPerProducer) +
               static_cast<size_t>(item.sequence)]
            .fetch_add(1);
    }

    // items seen exactly once, and items seen more than once
    void count(uint64_t& once, uint64_t& repeated) const {
        once = 0;
        repeated = 0;
        for (const std::atomic<int>& mark : _marks) {
            const int times = mark.load();
            if (times == 1) {
                once += 1;
            } else if (times > 1) {
                repeated += 1;
            }
        }
    }

private:
    int _itemsPerProducer;
    std::vector<std::atomic<int>> _marks;
};

}  // namespace

TEST_CASE("LockFreeStageQueue loses nothing and keeps each producer's order below the ceiling") {
    // the ceiling is never reached, so every item must come out
    LockFreeStageQueue<tagged_item> queue(static_cast<size_t>(PRODUCER_COUNT) * ITEMS_PER_PRODUCER,
                                          overflow_policy::drop_oldest);

    std::atomic<int> received{0};
    std::atomic<int> outOfOrder{0};
    std::thread consumer([&queue, &received, &outOfOrder]() {
        std::vector<int> next(PRODUCER_COUNT, 0);
        while (std::optional<tagged_item> item = queue.popWait()) {
            if (item->sequence != next[static_cast<size_t>(item->producer)]) {
                outOfOrder += 1;
            }
            next[static_cast<size_t>(item->producer)] = item->sequence + 1;
            received += 1;
        }
    });

    std::vector<std::thread> producers;
    producers.reserve(PRODUCER_COUNT);
    for (int producer = 0; producer < PRODUCER_COUNT; ++producer) {
        producers.emplace_back([&queue, producer]() {
            for (int sequence = 0; sequence < ITEMS_PER_PRODUCER; ++sequence) {
                queue.push(tagged_item{producer, sequence});
            }
        });
    }
    for (std::thread& producer : producers) {
        producer.join();
    }
    queue.close();
    consumer.join();

    REQUIRE(received == PRODUCER_COUNT * ITEMS_PER_PRODUCER);
    REQUIRE(outOfOrder == 0);
    const stage_queue_stats stats = queue.get_stats();
    REQUIRE(stats.droppedTotal == 0);
    REQUIRE(stats.rejectedTotal == 0);
    REQUIRE(stats.size == 0);
}

TEST_CASE("LockFreeStageQueue accounts for every item when one thread makes it overflow") {
    constexpr int ITEM_COUNT = 1000;
    LockFreeStageQueue<int> queue(8, overflow_policy::drop_oldest);

    uint64_t evicted = 0;
    for (int value = 0; value < ITEM_COUNT; ++value) {
        if (queue.push(value).evicted.has_value()) {
            evicted += 1;
        }
    }
    queue.close();

    uint64_t popped = 0;
    while (queue.popWait().has_value()) {
        popped += 1;
    }
    const stage_queue_stats stats = queue.get_stats();
    REQUIRE(stats.droppedTotal == evicted);
    REQUIRE(popped + evicted == ITEM_COUNT);
    REQUIRE(popped == queue.get_capacity());
    REQUIRE(stats.highWater == queue.get_capacity());
}

TEST_CASE("LockFreeStageQueue hands every item to exactly one holder when producers overflow it together") {
    // a small ceiling and a slow consumer: most items are evicted by the producers themselves
    LockFreeStageQueue<tagged_item> queue(8, overflow_policy::drop_oldest);
    SeenMarks seen(PRODUCER_COUNT, ITEMS_PER_PRODUCER);
    std::atomic<uint64_t> refused{0};
    std::atomic<uint64_t> evictedCount{0};
    std::atomic<uint64_t> poppedCount{0};

    std::thread consumer([&queue, &seen, &poppedCount]() {
        while (std::optional<tagged_item> item = queue.popWait()) {
            seen.mark(*item);
            poppedCount += 1;
            std::this_thread::yield();
        }
    });
    std::vector<std::thread> producers;
    producers.reserve(PRODUCER_COUNT);
    for (int producer = 0; producer < PRODUCER_COUNT; ++producer) {
        producers.emplace_back([&queue, &seen, &refused, &evictedCount, producer]() {
            for (int sequence = 0; sequence < ITEMS_PER_PRODUCER; ++sequence) {
                const tagged_item item{producer, sequence};
                stage_push_outcome<tagged_item> outcome = queue.push(item);
                if (outcome.evicted.has_value()) {
                    seen.mark(*outcome.evicted);
                    evictedCount += 1;
                }
                if (outcome.result == push_result::rejected) {
                    // a refused item stays with its producer
                    seen.mark(item);
                    refused += 1;
                }
            }
        });
    }
    for (std::thread& producer : producers) {
        producer.join();
    }
    queue.close();
    consumer.join();

    uint64_t once = 0;
    uint64_t repeated = 0;
    seen.count(once, repeated);
    REQUIRE(repeated == 0);
    REQUIRE(once == static_cast<uint64_t>(PRODUCER_COUNT) * ITEMS_PER_PRODUCER);

    const stage_queue_stats stats = queue.get_stats();
    REQUIRE(stats.droppedTotal == evictedCount);
    REQUIRE(stats.poppedTotal == poppedCount);
    REQUIRE(stats.rejectedTotal == refused);
    REQUIRE(stats.pushedTotal == stats.poppedTotal + stats.droppedTotal);
    REQUIRE(stats.size == 0);
    REQUIRE(stats.droppedTotal > 0);
}

TEST_CASE("LockFreeStageQueue hands every item to exactly one of several consumers") {
    constexpr int CONSUMER_COUNT = 3;
    LockFreeStageQueue<tagged_item> queue(64, overflow_policy::reject);
    SeenMarks seen(PRODUCER_COUNT, ITEMS_PER_PRODUCER);
    std::atomic<uint64_t> poppedCount{0};

    std::vector<std::thread> consumers;
    consumers.reserve(CONSUMER_COUNT);
    for (int consumer = 0; consumer < CONSUMER_COUNT; ++consumer) {
        consumers.emplace_back([&queue, &seen, &poppedCount]() {
            while (std::optional<tagged_item> item = queue.popWait()) {
                seen.mark(*item);
                poppedCount += 1;
            }
        });
    }
    std::vector<std::thread> producers;
    producers.reserve(PRODUCER_COUNT);
    for (int producer = 0; producer < PRODUCER_COUNT; ++producer) {
        producers.emplace_back([&queue, producer]() {
            for (int sequence = 0; sequence < ITEMS_PER_PRODUCER; ++sequence) {
                // the policy is reject: come back until the consumers have made room
                while (queue.push(tagged_item{producer, sequence}).result == push_result::rejected) {
                    std::this_thread::yield();
                }
            }
        });
    }
    for (std::thread& producer : producers) {
        producer.join();
    }
    queue.close();
    for (std::thread& consumer : consumers) {
        consumer.join();
    }

    uint64_t once = 0;
    uint64_t repeated = 0;
    seen.count(once, repeated);
    REQUIRE(repeated == 0);
    REQUIRE(once == static_cast<uint64_t>(PRODUCER_COUNT) * ITEMS_PER_PRODUCER);
    REQUIRE(poppedCount == static_cast<uint64_t>(PRODUCER_COUNT) * ITEMS_PER_PRODUCER);
    REQUIRE(queue.get_stats().size == 0);
}

TEST_CASE("LockFreeStageQueue loses no accepted item when it is closed while producers push") {
    constexpr int ROUNDS = 200;
    for (int round = 0; round < ROUNDS; ++round) {
        LockFreeStageQueue<int> queue(1024, overflow_policy::reject);
        std::atomic<uint64_t> accepted{0};
        std::atomic<bool> go{false};

        std::vector<std::thread> producers;
        producers.reserve(PRODUCER_COUNT);
        for (int producer = 0; producer < PRODUCER_COUNT; ++producer) {
            producers.emplace_back([&queue, &accepted, &go]() {
                while (!go.load()) {
                }
                for (int value = 0; value < 100; ++value) {
                    if (queue.push(value).result == push_result::accepted) {
                        accepted += 1;
                    }
                }
            });
        }
        uint64_t popped = 0;
        std::thread consumer([&queue, &popped]() {
            while (queue.popWait().has_value()) {
                popped += 1;
            }
        });
        go.store(true);
        queue.close();
        for (std::thread& producer : producers) {
            producer.join();
        }
        consumer.join();

        // the consumer was told the end only after the last accepted item
        REQUIRE(popped == accepted);
        REQUIRE(queue.get_stats().size == 0);
    }
}

TEST_CASE("LockFreeStageQueue stays consistent with more producers than spare nodes") {
    // capacity 1 and 32 producers: pushes collide, some may find no spare node and be refused
    LockFreeStageQueue<tagged_item> queue(1, overflow_policy::drop_oldest);
    SeenMarks seen(CROWD_COUNT, ITEMS_PER_CROWD_PRODUCER);
    std::atomic<uint64_t> refused{0};

    std::vector<std::thread> producers;
    producers.reserve(CROWD_COUNT);
    for (int producer = 0; producer < CROWD_COUNT; ++producer) {
        producers.emplace_back([&queue, &seen, &refused, producer]() {
            for (int sequence = 0; sequence < ITEMS_PER_CROWD_PRODUCER; ++sequence) {
                const tagged_item item{producer, sequence};
                stage_push_outcome<tagged_item> outcome = queue.push(item);
                if (outcome.evicted.has_value()) {
                    seen.mark(*outcome.evicted);
                }
                if (outcome.result == push_result::rejected) {
                    seen.mark(item);
                    refused += 1;
                }
            }
        });
    }
    for (std::thread& producer : producers) {
        producer.join();
    }
    queue.close();
    while (std::optional<tagged_item> item = queue.popWait()) {
        seen.mark(*item);
    }

    uint64_t once = 0;
    uint64_t repeated = 0;
    seen.count(once, repeated);
    REQUIRE(repeated == 0);
    REQUIRE(once == static_cast<uint64_t>(CROWD_COUNT) * ITEMS_PER_CROWD_PRODUCER);
    const stage_queue_stats stats = queue.get_stats();
    REQUIRE(stats.rejectedTotal == refused);
    REQUIRE(stats.pushedTotal + stats.rejectedTotal == static_cast<uint64_t>(CROWD_COUNT) * ITEMS_PER_CROWD_PRODUCER);
    REQUIRE(stats.size == 0);
}

namespace {

// stops one move of an item in the middle, so a test can act while a push is under way
struct move_gate {
    std::atomic<bool> armed{false};
    std::atomic<bool> entered{false};
    std::atomic<bool> released{false};
};

class GatedItem {
public:
    explicit GatedItem(move_gate& gate)
        : _gate(&gate) {
    }
    GatedItem(const GatedItem&) = default;
    GatedItem(GatedItem&& other) noexcept
        : _gate(other._gate) {
        if (_gate->armed.exchange(false)) {
            _gate->entered.store(true);
            while (!_gate->released.load()) {
                std::this_thread::yield();
            }
        }
    }
    GatedItem& operator=(const GatedItem&) = delete;
    GatedItem& operator=(GatedItem&&) = delete;
    ~GatedItem() = default;

private:
    move_gate* _gate;
};

// opens the gate when the test leaves, also on a failed check, so no thread is left spinning
class GateRelease {
public:
    explicit GateRelease(move_gate& gate)
        : _gate(gate) {
    }
    ~GateRelease() {
        _gate.released.store(true);
    }
    GateRelease(const GateRelease&) = delete;
    GateRelease& operator=(const GateRelease&) = delete;

private:
    move_gate& _gate;
};

}  // namespace

TEST_CASE("LockFreeStageQueue does not report the end while a push that began before the close is under way") {
    constexpr std::chrono::milliseconds WHILE_PUSHING(100);
    constexpr std::chrono::seconds LIMIT(10);
    move_gate gate;
    LockFreeStageQueue<GatedItem> queue(4, overflow_policy::drop_oldest);
    const GatedItem item(gate);

    // the producer passes the closed check and then stops inside push(), moving the item
    gate.armed.store(true);
    std::future<push_result> pushed = std::async(std::launch::async, [&queue, &item]() {
        return queue.push(item).result;
    });
    while (!gate.entered.load()) {
        std::this_thread::yield();
    }
    queue.close();
    std::future<bool> taken = std::async(std::launch::async, [&queue]() {
        return queue.popWait().has_value();
    });
    const GateRelease release(gate);

    // closed and empty, but an item is on its way: the consumer has to go on waiting
    REQUIRE(taken.wait_for(WHILE_PUSHING) == std::future_status::timeout);

    gate.released.store(true);
    REQUIRE(pushed.wait_for(LIMIT) == std::future_status::ready);
    REQUIRE(pushed.get() == push_result::accepted);
    REQUIRE(taken.wait_for(LIMIT) == std::future_status::ready);
    REQUIRE(taken.get());
    REQUIRE_FALSE(queue.popWait().has_value());
}
