#include <catch2/catch_test_macros.hpp>

#include "core/BoundedQueue.h"

TEST_CASE("BoundedQueue accepts up to the ceiling") {
    BoundedQueue<int> queue(2, overflow_policy::drop_oldest);
    REQUIRE(queue.push(1) == push_result::accepted);
    REQUIRE(queue.push(2) == push_result::accepted);
    REQUIRE(queue.get_size() == 2);
    REQUIRE(queue.get_dropped_total() == 0);
}

TEST_CASE("BoundedQueue drops the oldest item at the ceiling and counts it") {
    BoundedQueue<int> queue(2, overflow_policy::drop_oldest);
    queue.push(1);
    queue.push(2);
    REQUIRE(queue.push(3) == push_result::dropped_oldest);
    REQUIRE(queue.get_dropped_total() == 1);
    REQUIRE(queue.get_size() == 2);
    REQUIRE(queue.pop() == 2);
    REQUIRE(queue.pop() == 3);
    REQUIRE_FALSE(queue.pop().has_value());
}

TEST_CASE("BoundedQueue rejects the new item at the ceiling when the policy is reject") {
    BoundedQueue<int> queue(1, overflow_policy::reject);
    queue.push(1);
    REQUIRE(queue.push(2) == push_result::rejected);
    REQUIRE(queue.get_dropped_total() == 1);
    REQUIRE(queue.pop() == 1);
}

TEST_CASE("BoundedQueue raises a zero capacity to one") {
    BoundedQueue<int> queue(0, overflow_policy::drop_oldest);
    REQUIRE(queue.get_capacity() == 1);
    REQUIRE(queue.push(1) == push_result::accepted);
    REQUIRE(queue.push(2) == push_result::dropped_oldest);
}
