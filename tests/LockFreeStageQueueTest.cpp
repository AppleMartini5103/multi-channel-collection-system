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
