#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

struct buffer_pool_stats {
    uint64_t allocatedTotal = 0;  // buffers taken from the allocator
    uint64_t reusedTotal = 0;     // requests answered with a buffer that came back
    uint64_t discardedTotal = 0;  // buffers that came back and were freed: over the limit, or of another size
    size_t idleCount = 0;         // buffers waiting to be used again, right now
};

/**
 * @brief lends byte buffers of one size and takes them back when their last owner lets go
 *
 * a picture is megabytes: the allocator gets such a block from the operating system and gives it
 * back when it is freed, so every new picture pays for fresh pages again (design 4.18). a buffer
 * that is used again keeps its pages.
 *
 * a buffer leaves as a shared_ptr whose deleter returns it here. only a buffer without owners
 * comes back, so a picture that is still held is never handed out a second time.
 *
 * thread-safe: a picture is released by whichever stage drops it last. the lock covers one push
 * or pop of a pointer; allocating and freeing happen outside it.
 * P5: at most idleLimit buffers wait here; one that comes back beyond that is freed
 */
class BufferPool {
public:
    /**
     * @param idleLimit most buffers kept for reuse. zero keeps none: every request allocates
     */
    explicit BufferPool(size_t idleLimit);

    /**
     * @brief a buffer of exactly byteCount bytes
     *
     * the contents are whatever the previous user left: the caller overwrites all of it.
     * the buffer may outlive the pool; it is then freed instead of returned
     */
    std::shared_ptr<std::vector<uint8_t>> acquire(size_t byteCount);

    buffer_pool_stats get_stats() const;

private:
    struct shared_state {
        std::mutex mutex;
        std::vector<std::unique_ptr<std::vector<uint8_t>>> idle;  // guarded by mutex. never longer than idleLimit
        size_t idleLimit = 0;
        buffer_pool_stats stats;  // guarded by mutex
    };

    // the deleter of a lent buffer. holds the pool weakly: a buffer does not keep a closed pool alive
    struct return_to_pool {
        std::weak_ptr<shared_state> pool;
        void operator()(std::vector<uint8_t>* buffer) const noexcept;
    };

    std::shared_ptr<shared_state> _state;
};
