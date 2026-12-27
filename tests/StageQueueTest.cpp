#include <cstdint>

#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "pipeline/StageQueue.h"

namespace {

constexpr int PRODUCER_COUNT = 4;
constexpr int ITEMS_PER_PRODUCER = 5000;

}  // namespace

TEST_CASE("StageQueue hands the evicted item back when the oldest is dropped") {
    StageQueue<int> queue(2, overflow_policy::drop_oldest);
    REQUIRE(queue.push(1).result == push_result::accepted);
    REQUIRE(queue.push(2).result == push_result::accepted);

    const stage_push_outcome<int> outcome = queue.push(3);
    REQUIRE(outcome.result == push_result::dropped_oldest);
    REQUIRE(outcome.evicted == 1);

    const stage_queue_stats stats = queue.get_stats();
    REQUIRE(stats.droppedTotal == 1);
    REQUIRE(stats.pushedTotal == 3);
    REQUIRE(stats.size == 2);
    REQUIRE(stats.highWater == 2);
}

TEST_CASE("StageQueue rejects at the ceiling when the policy is reject") {
    StageQueue<int> queue(1, overflow_policy::reject);
    queue.push(1);
    const stage_push_outcome<int> outcome = queue.push(2);
    REQUIRE(outcome.result == push_result::rejected);
    REQUIRE_FALSE(outcome.evicted.has_value());
    REQUIRE(queue.get_stats().rejectedTotal == 1);
    REQUIRE(queue.tryPop() == 1);
}

TEST_CASE("StageQueue keeps the remaining items after close and then reports the end") {
    StageQueue<int> queue(4, overflow_policy::drop_oldest);
    queue.push(1);
    queue.push(2);
    queue.close();

    REQUIRE(queue.push(3).result == push_result::rejected);
    REQUIRE(queue.popWait() == 1);
    REQUIRE(queue.popWait() == 2);
    REQUIRE_FALSE(queue.popWait().has_value());
}

TEST_CASE("StageQueue close wakes a consumer that is waiting on an empty queue") {
    StageQueue<int> queue(4, overflow_policy::drop_oldest);
    std::promise<void> started;
    std::future<bool> ended = std::async(std::launch::async, [&queue, &started]() {
        started.set_value();
        return queue.popWait().has_value();
    });
    started.get_future().wait();
    queue.close();
    REQUIRE_FALSE(ended.get());
}

TEST_CASE("StageQueue loses nothing between several producers and one consumer below the ceiling") {
    // the ceiling is never reached, so every item must come out
    StageQueue<int> queue(static_cast<size_t>(PRODUCER_COUNT) * ITEMS_PER_PRODUCER, overflow_policy::drop_oldest);

    std::atomic<uint64_t> sum{0};
    std::atomic<int> received{0};
    std::thread consumer([&queue, &sum, &received]() {
        while (auto item = queue.popWait()) {
            sum += static_cast<uint64_t>(*item);
            received += 1;
        }
    });

    std::vector<std::thread> producers;
    producers.reserve(PRODUCER_COUNT);
    for (int producer = 0; producer < PRODUCER_COUNT; ++producer) {
        producers.emplace_back([&queue]() {
            for (int value = 1; value <= ITEMS_PER_PRODUCER; ++value) {
                queue.push(value);
            }
        });
    }
    for (std::thread& producer : producers) {
        producer.join();
    }
    queue.close();
    consumer.join();

    // 1 + 2 + ... + n = n (n + 1) / 2, once per producer
    const uint64_t expectedSum =
        static_cast<uint64_t>(PRODUCER_COUNT) * ITEMS_PER_PRODUCER * (ITEMS_PER_PRODUCER + 1) / 2;
    REQUIRE(received == PRODUCER_COUNT * ITEMS_PER_PRODUCER);
    REQUIRE(sum == expectedSum);
    REQUIRE(queue.get_stats().droppedTotal == 0);
}

TEST_CASE("StageQueue accounts for every item when a slow consumer makes it overflow") {
    constexpr int ITEM_COUNT = 1000;
    StageQueue<int> queue(8, overflow_policy::drop_oldest);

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
}

TEST_CASE("StageQueue tells at once that there is room when it is not full") {
    StageQueue<int> queue(2, overflow_policy::drop_oldest);
    queue.push(1);
    REQUIRE(queue.waitForRoom(std::chrono::milliseconds(0)));
}

TEST_CASE("StageQueue gives up waiting for room when nothing is taken out") {
    constexpr std::chrono::milliseconds LIMIT(50);
    StageQueue<int> queue(1, overflow_policy::drop_oldest);
    queue.push(1);
    const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
    REQUIRE_FALSE(queue.waitForRoom(LIMIT));
    REQUIRE(std::chrono::steady_clock::now() - before >= LIMIT);
    // the wait changed nothing
    REQUIRE(queue.get_stats().size == 1);
    REQUIRE(queue.get_stats().droppedTotal == 0);
}

TEST_CASE("StageQueue ends the wait for room when the consumer takes an item") {
    constexpr std::chrono::seconds LIMIT(10);
    StageQueue<int> queue(1, overflow_policy::drop_oldest);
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

TEST_CASE("StageQueue ends the wait for room without room when it is closed") {
    constexpr std::chrono::seconds LIMIT(10);
    StageQueue<int> queue(1, overflow_policy::drop_oldest);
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

TEST_CASE("StageQueue is used through the stage queue interface") {
    StageQueue<int> concrete(2, overflow_policy::drop_oldest);
    IStageQueue<int>& queue = concrete;

    REQUIRE(queue.push(1).result == push_result::accepted);
    REQUIRE(queue.get_capacity() == 2);
    REQUIRE(queue.tryPop() == 1);
    queue.close();
    REQUIRE(queue.isClosed());
    REQUIRE_FALSE(queue.popWait().has_value());
    REQUIRE_FALSE(queue.waitForRoom(std::chrono::milliseconds(1)));
    REQUIRE(queue.get_stats().poppedTotal == 1);
}
