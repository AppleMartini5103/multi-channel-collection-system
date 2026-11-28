#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>

#include <uv.h>

#include "core/BoundedQueue.h"

/**
 * @brief owns the libuv loop
 *
 * post() and stop() are the only calls allowed from another thread.
 * everything else runs on the thread that called run()
 */
class UvLoop {
public:
    /**
     * @param postCapacity ceiling of the cross-thread task queue. a post over the ceiling is rejected
     */
    explicit UvLoop(size_t postCapacity);
    ~UvLoop();

    UvLoop(const UvLoop&) = delete;
    UvLoop& operator=(const UvLoop&) = delete;

    uv_loop_t* get_handle();

    /**
     * @brief run until stop() is called. blocks the calling thread, which becomes the loop thread
     */
    void run();

    /**
     * @brief thread-safe. queue a task for the loop thread
     * @return false when the queue is full and the task was rejected
     */
    bool post(std::function<void()> task);

    /**
     * @brief thread-safe. make run() return after the tasks already queued have run
     */
    void stop();

    uint64_t get_rejected_total() const;

private:
    // libuv callback
    static void on_async(uv_async_t* handle);

    void drainPending();

    uv_loop_t _loop;
    uv_async_t _async;
    mutable std::mutex _mutex;
    BoundedQueue<std::function<void()>> _pending;  // guarded by _mutex
    bool _stopRequested;                           // guarded by _mutex
};
