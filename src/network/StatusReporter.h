#pragma once

#include <cstddef>
#include <cstdint>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/IComponent.h"
#include "network/IStatusSender.h"

struct status_reporter_config {
    std::chrono::milliseconds period{0};      // time between two statuses
    std::chrono::milliseconds retryDelay{0};  // wait after a failed send before the one retry
};

struct status_reporter_counters {
    uint64_t sentTotal = 0;    // statuses that arrived, counted per receiver
    uint64_t failedTotal = 0;  // sends that failed, retries included
    uint64_t retryTotal = 0;   // periods in which a retry was made
};

// builds the status document to send. called from the reporter thread only
using status_provider_t = std::function<std::string()>;

/**
 * @brief sends the status once per period to every receiver (assignment 3.4, 3.5)
 *
 * owns one thread that does nothing but wait and send, so a slow or dead server never holds
 * up capture, encoding or storage (P2). nothing is queued: at most one status is on its way,
 * and a status that could not be delivered is replaced by a newer one.
 *
 * one status is built per period and the same document goes to every sender. when a send
 * failed, the reporter waits retryDelay, builds the then latest status and sends it once more
 * to the senders that failed, then returns to the normal period whatever the outcome
 * (user decision 2026-11-28). every failure is logged and counted (P4).
 *
 * start() and stop() belong to one controlling thread; get_counters() is safe from any thread
 */
class StatusReporter final : public IComponent {
public:
    StatusReporter(const status_reporter_config& config, status_provider_t provider,
                   std::vector<std::unique_ptr<IStatusSender>> senders);
    ~StatusReporter() override;

    StatusReporter(const StatusReporter&) = delete;
    StatusReporter& operator=(const StatusReporter&) = delete;

    const char* get_name() const override;
    bool initialize() override;
    bool start() override;

    /**
     * @brief ends the thread. waits for a send in progress, which is bounded by the sender's timeouts
     */
    void stop() override;

    status_reporter_counters get_counters() const;

private:
    void run();
    bool waitUntil(std::chrono::steady_clock::time_point deadline);
    std::vector<size_t> sendTo(const std::vector<size_t>& targets);

    status_reporter_config _config;
    status_provider_t _provider;
    std::vector<std::unique_ptr<IStatusSender>> _senders;

    mutable std::mutex _mutex;
    std::condition_variable _wake;
    bool _stopRequested;                 // guarded by _mutex
    status_reporter_counters _counters;  // guarded by _mutex
    std::vector<bool> _lastSendOk;       // per sender. reporter thread only

    std::thread _thread;
    bool _initialized;
};
