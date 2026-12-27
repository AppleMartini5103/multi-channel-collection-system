#include <memory>
#include <string>

#include <catch2/catch_test_macros.hpp>

#include "pipeline/LockFreeStageQueue.h"
#include "pipeline/StageQueue.h"
#include "pipeline/StageQueueFactory.h"

TEST_CASE("makeStageQueue builds the mutex queue for the mutex backend") {
    const std::unique_ptr<IStageQueue<int>> queue =
        makeStageQueue<int>(stage_queue_backend::mutex, 3, overflow_policy::drop_oldest);
    REQUIRE(queue != nullptr);
    REQUIRE(dynamic_cast<StageQueue<int>*>(queue.get()) != nullptr);
    REQUIRE(queue->get_capacity() == 3);
}

TEST_CASE("makeStageQueue builds the lock-free queue for the lock-free backend") {
    const std::unique_ptr<IStageQueue<int>> queue =
        makeStageQueue<int>(stage_queue_backend::lock_free, 3, overflow_policy::drop_oldest);
    REQUIRE(queue != nullptr);
    REQUIRE(dynamic_cast<LockFreeStageQueue<int>*>(queue.get()) != nullptr);
    REQUIRE(queue->get_capacity() == 3);
}

TEST_CASE("makeStageQueue hands the overflow policy to the queue it builds") {
    for (const stage_queue_backend backend : {stage_queue_backend::mutex, stage_queue_backend::lock_free}) {
        const std::unique_ptr<IStageQueue<int>> dropping =
            makeStageQueue<int>(backend, 1, overflow_policy::drop_oldest);
        dropping->push(1);
        REQUIRE(dropping->push(2).result == push_result::dropped_oldest);

        const std::unique_ptr<IStageQueue<int>> rejecting = makeStageQueue<int>(backend, 1, overflow_policy::reject);
        rejecting->push(1);
        REQUIRE(rejecting->push(2).result == push_result::rejected);
    }
}

TEST_CASE("makeStageQueue falls back to the mutex queue for a backend it does not know") {
    // a value outside the enumeration, as a damaged setting would give
    const stage_queue_backend unknown = static_cast<stage_queue_backend>(99);
    const std::unique_ptr<IStageQueue<int>> queue = makeStageQueue<int>(unknown, 2, overflow_policy::drop_oldest);
    REQUIRE(dynamic_cast<StageQueue<int>*>(queue.get()) != nullptr);
}

TEST_CASE("toText names the stage queue backends as the configuration does") {
    REQUIRE(std::string(toText(stage_queue_backend::mutex)) == "mutex");
    REQUIRE(std::string(toText(stage_queue_backend::lock_free)) == "lock_free");
}
