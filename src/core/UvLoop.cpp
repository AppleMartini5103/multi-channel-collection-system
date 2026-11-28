#include "core/UvLoop.h"

#include <exception>
#include <utility>
#include <vector>

#include "util/log/Logger.h"

UvLoop::UvLoop(size_t postCapacity)
    : _loop{}
    , _async{}
    , _pending(postCapacity, overflow_policy::reject)
    , _stopRequested(false) {
    uv_loop_init(&_loop);
    uv_async_init(&_loop, &_async, on_async);
    _async.data = this;
}

UvLoop::~UvLoop() {
    uv_close(reinterpret_cast<uv_handle_t*>(&_async), nullptr);
    // let the close callbacks run before the loop memory goes away
    uv_run(&_loop, UV_RUN_DEFAULT);
    uv_loop_close(&_loop);
}

uv_loop_t* UvLoop::get_handle() {
    return &_loop;
}

void UvLoop::run() {
    uv_run(&_loop, UV_RUN_DEFAULT);
}

bool UvLoop::post(std::function<void()> task) {
    uint64_t rejectedTotal = 0;
    bool accepted = false;
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        accepted = _pending.push(std::move(task)) == push_result::accepted;
        rejectedTotal = _pending.get_dropped_total();
    }
    if (!accepted) {
        LOG_WARN(loop, sys, "rejected reason=post_queue_full rejected_total={}", rejectedTotal);
        return false;
    }
    uv_async_send(&_async);
    return true;
}

void UvLoop::stop() {
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _stopRequested = true;
    }
    uv_async_send(&_async);
}

uint64_t UvLoop::get_rejected_total() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _pending.get_dropped_total();
}

void UvLoop::on_async(uv_async_t* handle) {
    auto* uvLoop = static_cast<UvLoop*>(handle->data);
    uvLoop->drainPending();
}

void UvLoop::drainPending() {
    std::vector<std::function<void()>> tasks;
    bool stopRequested = false;
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        tasks.reserve(_pending.get_size());
        while (auto task = _pending.pop()) {
            tasks.push_back(std::move(*task));
        }
        stopRequested = _stopRequested;
    }
    for (auto& task : tasks) {
        // an exception must not cross the C callback boundary
        try {
            task();
        } catch (const std::exception& error) {
            LOG_ERROR(loop, sys, "task failed what={}", error.what());
        } catch (...) {
            LOG_ERROR(loop, sys, "task failed what=unknown");
        }
    }
    if (stopRequested) {
        uv_stop(&_loop);
    }
}
