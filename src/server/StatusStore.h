#pragma once

#include <mutex>
#include <optional>
#include <string>

#include "model/CollectorStatus.h"

struct stored_status {
    collector_status status;
    std::string receivedAt;  // local time of the server, YYYY-MM-DD HH:MM:SS.mmm
};

/**
 * @brief the latest status the server received (user decision 2026-11-29: one status, the latest)
 *
 * thread-safe: the request threads of the server write and read it
 */
class StatusStore {
public:
    void put(const collector_status& status, const std::string& receivedAt) {
        const std::lock_guard<std::mutex> lock(_mutex);
        _latest = stored_status{status, receivedAt};
    }

    std::optional<stored_status> get_latest() const {
        const std::lock_guard<std::mutex> lock(_mutex);
        return _latest;
    }

private:
    mutable std::mutex _mutex;
    std::optional<stored_status> _latest;  // guarded by _mutex
};
