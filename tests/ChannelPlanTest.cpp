#include <cstddef>
#include <cstdint>

#include <atomic>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "pipeline/ChannelPlan.h"

TEST_CASE("ChannelPlan answers its first count for every tick until it is changed") {
    const ChannelPlan plan(4);
    REQUIRE(plan.get_count_at(0) == 4);
    REQUIRE(plan.get_count_at(1000000) == 4);
    REQUIRE(plan.get_latest_count() == 4);
}

TEST_CASE("ChannelPlan answers the new count from the tick of the change on, and the old one below it") {
    ChannelPlan plan(4);
    REQUIRE(plan.change(3, 100));
    REQUIRE(plan.get_count_at(0) == 4);
    REQUIRE(plan.get_count_at(99) == 4);
    // the boundary tick itself has the new count
    REQUIRE(plan.get_count_at(100) == 3);
    REQUIRE(plan.get_count_at(101) == 3);
    // the latest count is known before its tick has come
    REQUIRE(plan.get_latest_count() == 3);

    REQUIRE(plan.change(4, 250));
    REQUIRE(plan.get_count_at(99) == 4);
    REQUIRE(plan.get_count_at(100) == 3);
    REQUIRE(plan.get_count_at(249) == 3);
    REQUIRE(plan.get_count_at(250) == 4);
    REQUIRE(plan.get_latest_count() == 4);
}

TEST_CASE("ChannelPlan refuses a change that is not after the one before it") {
    ChannelPlan plan(4);
    REQUIRE(plan.change(3, 100));
    REQUIRE_FALSE(plan.change(4, 100));
    REQUIRE_FALSE(plan.change(4, 50));
    REQUIRE(plan.get_count_at(100) == 3);
    REQUIRE(plan.get_latest_count() == 3);
    // a change at tick 0 would replace the first count: refused as well
    ChannelPlan fresh(3);
    REQUIRE_FALSE(fresh.change(4, 0));
    REQUIRE(fresh.change(4, 1));
    REQUIRE(fresh.get_count_at(0) == 3);
    REQUIRE(fresh.get_count_at(1) == 4);
}

TEST_CASE("ChannelPlan places a change at the earliest tick it may have, never at or below the change before it") {
    ChannelPlan plan(4);
    // nothing in the way: the tick that was asked for
    REQUIRE(plan.changeFrom(3, 100) == 100);
    REQUIRE(plan.get_count_at(99) == 4);
    REQUIRE(plan.get_count_at(100) == 3);
    // asked for the same tick again: one tick later, so that the change before it lasts one tick
    REQUIRE(plan.changeFrom(4, 100) == 101);
    REQUIRE(plan.get_count_at(100) == 3);
    REQUIRE(plan.get_count_at(101) == 4);
    // asked for a tick that is long over
    REQUIRE(plan.changeFrom(3, 7) == 102);
    REQUIRE(plan.get_count_at(102) == 3);
    // tick 0 keeps the first count
    ChannelPlan fresh(3);
    REQUIRE(fresh.changeFrom(4, 0) == 1);
    REQUIRE(fresh.get_count_at(0) == 3);
    REQUIRE(fresh.get_count_at(1) == 4);
}

TEST_CASE("ChannelPlan forgets its oldest changes and answers old ticks with the oldest count it remembers") {
    ChannelPlan plan(4);
    // twenty changes: 3 from tick 10, 4 from tick 20, 3 from tick 30, ...
    for (uint64_t index = 1; index <= 20; ++index) {
        REQUIRE(plan.change(index % 2 == 1 ? 3 : 4, index * 10));
    }
    // the recent ones are exact
    REQUIRE(plan.get_count_at(200) == 4);
    REQUIRE(plan.get_count_at(199) == 3);
    REQUIRE(plan.get_count_at(190) == 3);
    REQUIRE(plan.get_count_at(189) == 4);
    REQUIRE(plan.get_latest_count() == 4);
    // the oldest are gone. the answer is a count the plan once had, never something else
    const size_t old = plan.get_count_at(5);
    REQUIRE((old == 3 || old == 4));
}

TEST_CASE("ChannelPlan can be asked from several threads while it is changed") {
    ChannelPlan plan(4);
    std::atomic<bool> done{false};
    std::atomic<int> wrong{0};
    std::vector<std::thread> readers;
    for (int index = 0; index < 3; ++index) {
        readers.emplace_back([&plan, &done, &wrong]() {
            while (!done.load()) {
                const size_t count = plan.get_count_at(1000000000);
                if (count != 3 && count != 4) {
                    wrong.fetch_add(1);
                }
            }
        });
    }
    for (uint64_t index = 1; index <= 2000; ++index) {
        plan.change(index % 2 == 1 ? 3 : 4, index);
    }
    done.store(true);
    for (std::thread& reader : readers) {
        reader.join();
    }
    REQUIRE(wrong.load() == 0);
    REQUIRE(plan.get_latest_count() == 4);
}
