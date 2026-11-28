#include <cstddef>
#include <cstdint>

#include <atomic>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/MessageBus.h"
#include "core/StateSlot.h"
#include "core/UvLoop.h"

namespace {

constexpr size_t TEST_POST_CAPACITY = 64;
constexpr int THREAD_COUNT = 4;
constexpr int POSTS_PER_THREAD = 200;

struct test_event {
    int value = 0;
};

struct test_state {
    int counter = 0;
    std::string text;
};

}  // namespace

TEST_CASE("UvLoop runs posted tasks on the loop thread and returns after stop") {
    UvLoop loop(TEST_POST_CAPACITY);
    std::thread::id taskThread;
    int ran = 0;

    REQUIRE(loop.post([&taskThread, &ran]() {
        taskThread = std::this_thread::get_id();
        ran += 1;
    }));
    loop.stop();
    loop.run();

    REQUIRE(ran == 1);
    REQUIRE(taskThread == std::this_thread::get_id());
}

TEST_CASE("UvLoop rejects a post over the ceiling and counts it") {
    UvLoop loop(2);
    int ran = 0;
    REQUIRE(loop.post([&ran]() {
        ran += 1;
    }));
    REQUIRE(loop.post([&ran]() {
        ran += 1;
    }));
    REQUIRE_FALSE(loop.post([&ran]() {
        ran += 1;
    }));
    REQUIRE(loop.get_rejected_total() == 1);

    loop.stop();
    loop.run();
    REQUIRE(ran == 2);
}

TEST_CASE("UvLoop survives a task that throws") {
    UvLoop loop(TEST_POST_CAPACITY);
    int ran = 0;
    loop.post([]() {
        throw std::runtime_error("boom");
    });
    loop.post([&ran]() {
        ran += 1;
    });
    loop.stop();
    loop.run();
    REQUIRE(ran == 1);
}

TEST_CASE("UvLoop takes posts from several threads while it runs") {
    UvLoop loop(static_cast<size_t>(THREAD_COUNT) * POSTS_PER_THREAD);
    int ran = 0;  // touched by the loop thread only
    std::atomic<int> accepted{0};

    std::thread loopThread([&loop]() {
        loop.run();
    });
    std::vector<std::thread> posters;
    posters.reserve(THREAD_COUNT);
    for (int index = 0; index < THREAD_COUNT; ++index) {
        posters.emplace_back([&loop, &ran, &accepted]() {
            for (int post = 0; post < POSTS_PER_THREAD; ++post) {
                if (loop.post([&ran]() {
                        ran += 1;
                    })) {
                    accepted += 1;
                }
            }
        });
    }
    for (std::thread& poster : posters) {
        poster.join();
    }
    loop.stop();
    loopThread.join();

    REQUIRE(accepted == THREAD_COUNT * POSTS_PER_THREAD);
    REQUIRE(ran == accepted);
}

TEST_CASE("MessageBus delivers a message to every subscriber of its type") {
    MessageBus bus(8);
    int first = 0;
    int second = 0;
    bus.subscribe<test_event>([&first](const test_event& event) {
        first += event.value;
    });
    bus.subscribe<test_event>([&second](const test_event& event) {
        second += event.value;
    });

    bus.publish(test_event{5});
    REQUIRE(first == 0);  // nothing is delivered before drain
    bus.drain();
    REQUIRE(first == 5);
    REQUIRE(second == 5);
}

TEST_CASE("MessageBus stops delivering after unsubscribe") {
    MessageBus bus(8);
    int received = 0;
    const subscription_id_t id = bus.subscribe<test_event>([&received](const test_event&) {
        received += 1;
    });
    bus.publish(test_event{1});
    bus.drain();
    bus.unsubscribe(id);
    bus.publish(test_event{1});
    bus.drain();
    REQUIRE(received == 1);
}

TEST_CASE("MessageBus drops the oldest message at the ceiling and counts it") {
    MessageBus bus(2);
    std::vector<int> received;
    bus.subscribe<test_event>([&received](const test_event& event) {
        received.push_back(event.value);
    });

    bus.publish(test_event{1});
    bus.publish(test_event{2});
    bus.publish(test_event{3});
    REQUIRE(bus.get_dropped_total() == 1);
    bus.drain();
    REQUIRE(received == std::vector<int>{2, 3});
}

TEST_CASE("StateSlot gives readers a snapshot that later writes do not change") {
    StateSlot<test_state> slot;
    slot.update([](test_state& state) {
        state.counter = 1;
        state.text = "first";
    });
    const std::shared_ptr<const test_state> before = slot.get_snapshot();
    slot.update([](test_state& state) {
        state.counter = 2;
    });

    REQUIRE(before->counter == 1);
    REQUIRE(before->text == "first");
    REQUIRE(slot.get_snapshot()->counter == 2);
    REQUIRE(slot.get_snapshot()->text == "first");
}
