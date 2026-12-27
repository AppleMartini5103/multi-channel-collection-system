#include <cstdint>

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "util/BufferPool.h"

namespace {

constexpr size_t PICTURE_BYTES = 4096;
constexpr size_t IDLE_LIMIT = 2;
constexpr int THREADS = 4;
constexpr int ROUNDS = 500;

}  // namespace

TEST_CASE("BufferPool gives a buffer of the size that was asked for") {
    BufferPool pool(IDLE_LIMIT);
    const std::shared_ptr<std::vector<uint8_t>> buffer = pool.acquire(PICTURE_BYTES);
    REQUIRE(buffer != nullptr);
    REQUIRE(buffer->size() == PICTURE_BYTES);

    const buffer_pool_stats stats = pool.get_stats();
    REQUIRE(stats.allocatedTotal == 1);
    REQUIRE(stats.reusedTotal == 0);
    REQUIRE(stats.idleCount == 0);
}

TEST_CASE("BufferPool hands a released buffer out again") {
    BufferPool pool(IDLE_LIMIT);
    std::shared_ptr<std::vector<uint8_t>> first = pool.acquire(PICTURE_BYTES);
    const uint8_t* const address = first->data();
    first.reset();
    REQUIRE(pool.get_stats().idleCount == 1);

    const std::shared_ptr<std::vector<uint8_t>> second = pool.acquire(PICTURE_BYTES);
    REQUIRE(second->data() == address);
    REQUIRE(second->size() == PICTURE_BYTES);
    const buffer_pool_stats stats = pool.get_stats();
    REQUIRE(stats.allocatedTotal == 1);
    REQUIRE(stats.reusedTotal == 1);
    REQUIRE(stats.idleCount == 0);
}

TEST_CASE("BufferPool never hands out a buffer that someone still holds") {
    BufferPool pool(IDLE_LIMIT);
    const std::shared_ptr<std::vector<uint8_t>> held = pool.acquire(PICTURE_BYTES);
    (*held)[0] = 0xAB;
    // a second owner, as a picture has while it waits in a queue
    const std::shared_ptr<const std::vector<uint8_t>> reader = held;

    const std::shared_ptr<std::vector<uint8_t>> other = pool.acquire(PICTURE_BYTES);
    (*other)[0] = 0xCD;
    REQUIRE(other->data() != held->data());
    REQUIRE((*reader)[0] == 0xAB);
    REQUIRE(pool.get_stats().allocatedTotal == 2);
}

TEST_CASE("BufferPool keeps a buffer until its last owner lets go") {
    BufferPool pool(IDLE_LIMIT);
    std::shared_ptr<std::vector<uint8_t>> writer = pool.acquire(PICTURE_BYTES);
    std::shared_ptr<const std::vector<uint8_t>> reader = writer;
    writer.reset();
    REQUIRE(pool.get_stats().idleCount == 0);
    reader.reset();
    REQUIRE(pool.get_stats().idleCount == 1);
}

TEST_CASE("BufferPool keeps no more idle buffers than its limit") {
    BufferPool pool(IDLE_LIMIT);
    std::vector<std::shared_ptr<std::vector<uint8_t>>> buffers;
    for (size_t index = 0; index < IDLE_LIMIT + 3; ++index) {
        buffers.push_back(pool.acquire(PICTURE_BYTES));
    }
    buffers.clear();

    const buffer_pool_stats stats = pool.get_stats();
    REQUIRE(stats.idleCount == IDLE_LIMIT);
    REQUIRE(stats.discardedTotal == 3);
    REQUIRE(stats.allocatedTotal == IDLE_LIMIT + 3);
}

TEST_CASE("BufferPool with a limit of zero keeps nothing") {
    BufferPool pool(0);
    std::shared_ptr<std::vector<uint8_t>> buffer = pool.acquire(PICTURE_BYTES);
    buffer.reset();
    buffer = pool.acquire(PICTURE_BYTES);
    REQUIRE(buffer->size() == PICTURE_BYTES);

    const buffer_pool_stats stats = pool.get_stats();
    REQUIRE(stats.idleCount == 0);
    REQUIRE(stats.reusedTotal == 0);
    REQUIRE(stats.allocatedTotal == 2);
    REQUIRE(stats.discardedTotal == 1);
}

TEST_CASE("BufferPool does not answer a request with an idle buffer of another size") {
    BufferPool pool(IDLE_LIMIT);
    pool.acquire(PICTURE_BYTES).reset();
    REQUIRE(pool.get_stats().idleCount == 1);

    const std::shared_ptr<std::vector<uint8_t>> larger = pool.acquire(PICTURE_BYTES * 2);
    REQUIRE(larger->size() == PICTURE_BYTES * 2);
    const std::shared_ptr<std::vector<uint8_t>> empty = pool.acquire(0);
    REQUIRE(empty != nullptr);
    REQUIRE(empty->empty());

    const buffer_pool_stats stats = pool.get_stats();
    REQUIRE(stats.reusedTotal == 0);
    REQUIRE(stats.allocatedTotal == 3);
    REQUIRE(stats.discardedTotal == 1);  // the idle buffer of the old size
    REQUIRE(stats.idleCount == 0);
}

TEST_CASE("BufferPool lets a buffer outlive it") {
    std::shared_ptr<std::vector<uint8_t>> survivor;
    {
        BufferPool pool(IDLE_LIMIT);
        survivor = pool.acquire(PICTURE_BYTES);
        pool.acquire(PICTURE_BYTES).reset();  // one idle buffer goes with the pool
    }
    (*survivor)[PICTURE_BYTES - 1] = 0x5A;
    REQUIRE((*survivor)[PICTURE_BYTES - 1] == 0x5A);
    survivor.reset();  // freed, not returned: must not touch the pool
    SUCCEED();
}

TEST_CASE("BufferPool takes buffers back from other threads than the one that asked") {
    BufferPool pool(IDLE_LIMIT);
    std::atomic<int> wrongContent{0};
    std::vector<std::thread> threads;
    for (int id = 0; id < THREADS; ++id) {
        threads.emplace_back([&pool, &wrongContent, id] {
            for (int round = 0; round < ROUNDS; ++round) {
                std::shared_ptr<std::vector<uint8_t>> buffer = pool.acquire(PICTURE_BYTES);
                const uint8_t mark = static_cast<uint8_t>(id + 1);
                (*buffer)[0] = mark;
                (*buffer)[PICTURE_BYTES - 1] = mark;
                // the last owner is another thread, as with a picture that crosses the stages
                std::thread releaser([moved = std::move(buffer), mark, &wrongContent]() mutable {
                    if ((*moved)[0] != mark || (*moved)[PICTURE_BYTES - 1] != mark) {
                        wrongContent.fetch_add(1);
                    }
                    moved.reset();
                });
                releaser.join();
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    const buffer_pool_stats stats = pool.get_stats();
    REQUIRE(wrongContent.load() == 0);
    REQUIRE(stats.allocatedTotal + stats.reusedTotal == static_cast<uint64_t>(THREADS) * ROUNDS);
    REQUIRE(stats.idleCount <= IDLE_LIMIT);
    REQUIRE(stats.allocatedTotal == stats.discardedTotal + stats.idleCount);
}
