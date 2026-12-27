#pragma once

#include <cstddef>
#include <memory>

#include "core/BoundedQueue.h"
#include "pipeline/IStageQueue.h"
#include "pipeline/LockFreeStageQueue.h"
#include "pipeline/StageQueue.h"

// which implementation carries the items between the stages. setting key queue.backend
enum class stage_queue_backend {
    mutex,
    lock_free
};

inline const char* toText(stage_queue_backend backend) {
    switch (backend) {
        case stage_queue_backend::lock_free:
            return "lock_free";
        case stage_queue_backend::mutex:
        default:
            return "mutex";
    }
}

/**
 * @brief build the stage queue of the given backend
 * @return never null. a backend outside the enumeration gives the mutex queue, the default
 */
template <typename T>
std::unique_ptr<IStageQueue<T>> makeStageQueue(stage_queue_backend backend, size_t capacity, overflow_policy policy) {
    switch (backend) {
        case stage_queue_backend::lock_free:
            return std::make_unique<LockFreeStageQueue<T>>(capacity, policy);
        case stage_queue_backend::mutex:
        default:
            return std::make_unique<StageQueue<T>>(capacity, policy);
    }
}
