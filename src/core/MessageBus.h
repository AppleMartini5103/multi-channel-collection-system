#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/BoundedQueue.h"
#include "util/log/Logger.h"

using subscription_id_t = uint64_t;

/**
 * @brief typed publish and subscribe
 *
 * runs on the loop thread only. producers never know their consumers.
 * the owner calls drain() once per loop turn
 */
class MessageBus {
public:
    explicit MessageBus(size_t capacity)
        : _queue(capacity, overflow_policy::drop_oldest) {
    }

    MessageBus(const MessageBus&) = delete;
    MessageBus& operator=(const MessageBus&) = delete;

    template <typename T>
    subscription_id_t subscribe(std::function<void(const T&)> handler) {
        const subscription_id_t id = ++_lastId;
        _handlers[std::type_index(typeid(T))].push_back({id, [handler](const void* message) {
                                                             handler(*static_cast<const T*>(message));
                                                         }});
        return id;
    }

    void unsubscribe(subscription_id_t id) {
        for (auto& entry : _handlers) {
            auto& list = entry.second;
            for (auto it = list.begin(); it != list.end(); ++it) {
                if (it->id == id) {
                    list.erase(it);
                    return;
                }
            }
        }
    }

    template <typename T>
    void publish(T message) {
        auto shared = std::make_shared<const T>(std::move(message));
        const push_result result = _queue.push([this, shared]() {
            dispatch(std::type_index(typeid(T)), shared.get());
        });
        if (result != push_result::accepted) {
            LOG_WARN(bus, sys, "dropped reason=queue_full policy=drop_oldest dropped_total={}",
                     _queue.get_dropped_total());
        }
    }

    void drain() {
        while (auto task = _queue.pop()) {
            (*task)();
        }
    }

    size_t get_pending_count() const {
        return _queue.get_size();
    }

    uint64_t get_dropped_total() const {
        return _queue.get_dropped_total();
    }

private:
    struct handler_entry {
        subscription_id_t id;
        std::function<void(const void*)> invoke;
    };

    void dispatch(std::type_index type, const void* message) {
        const auto found = _handlers.find(type);
        if (found == _handlers.end()) {
            return;
        }
        // copy: a handler may subscribe or unsubscribe while we iterate
        const std::vector<handler_entry> handlers = found->second;
        for (const auto& entry : handlers) {
            entry.invoke(message);
        }
    }

    BoundedQueue<std::function<void()>> _queue;
    std::unordered_map<std::type_index, std::vector<handler_entry>> _handlers;
    subscription_id_t _lastId = 0;
};
