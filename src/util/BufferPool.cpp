#include "util/BufferPool.h"

#include <utility>

BufferPool::BufferPool(size_t idleLimit)
    : _state(std::make_shared<shared_state>()) {
    _state->idleLimit = idleLimit;
    // room for every idle buffer now: taking one back must not allocate, it runs in a deleter
    _state->idle.reserve(idleLimit);
}

std::shared_ptr<std::vector<uint8_t>> BufferPool::acquire(size_t byteCount) {
    std::unique_ptr<std::vector<uint8_t>> buffer;
    {
        const std::lock_guard<std::mutex> lock(_state->mutex);
        if (!_state->idle.empty()) {
            buffer = std::move(_state->idle.back());
            _state->idle.pop_back();
        }
        if (buffer && buffer->size() == byteCount) {
            _state->stats.reusedTotal += 1;
        } else {
            _state->stats.allocatedTotal += 1;
            if (buffer) {
                _state->stats.discardedTotal += 1;
            }
        }
    }
    if (!buffer || buffer->size() != byteCount) {
        // outside the lock: freeing the buffer of another size and getting memory can take long
        buffer = std::make_unique<std::vector<uint8_t>>(byteCount);
    }
    std::unique_ptr<std::vector<uint8_t>, return_to_pool> lent(buffer.release(), return_to_pool{_state});
    return std::shared_ptr<std::vector<uint8_t>>(std::move(lent));
}

buffer_pool_stats BufferPool::get_stats() const {
    const std::lock_guard<std::mutex> lock(_state->mutex);
    buffer_pool_stats stats = _state->stats;
    stats.idleCount = _state->idle.size();
    return stats;
}

void BufferPool::return_to_pool::operator()(std::vector<uint8_t>* buffer) const noexcept {
    std::unique_ptr<std::vector<uint8_t>> owned(buffer);
    // a deleter must not throw. locking can (std::system_error): the buffer is then freed by owned
    try {
        const std::shared_ptr<shared_state> state = pool.lock();
        if (!state) {
            return;  // the pool is gone: owned frees the buffer
        }
        const std::lock_guard<std::mutex> lock(state->mutex);
        if (state->idle.size() < state->idleLimit) {
            state->idle.push_back(std::move(owned));  // within the reserved room: no allocation
            return;
        }
        state->stats.discardedTotal += 1;
        // owned frees the buffer after the lock is released: declared before the lock
    } catch (...) {  // NOLINT(bugprone-empty-catch) nothing to report to: the buffer is freed, not returned
    }
}
