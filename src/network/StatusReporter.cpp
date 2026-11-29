#include "network/StatusReporter.h"

#include <algorithm>
#include <exception>
#include <utility>

#include "util/log/Logger.h"

StatusReporter::StatusReporter(const status_reporter_config& config, status_provider_t provider,
                               std::vector<std::unique_ptr<IStatusSender>> senders)
    : _config(config)
    , _provider(std::move(provider))
    , _senders(std::move(senders))
    , _stopRequested(false)
    , _lastSendOk(_senders.size(), true)
    , _initialized(false) {
}

StatusReporter::~StatusReporter() {
    stop();
}

const char* StatusReporter::get_name() const {
    return "status_reporter";
}

bool StatusReporter::initialize() {
    const bool senderMissing =
        std::any_of(_senders.begin(), _senders.end(), [](const std::unique_ptr<IStatusSender>& sender) {
            return sender == nullptr;
        });
    if (!_provider || _senders.empty() || senderMissing) {
        LOG_ERROR(status, cfg, "status reporter refused reason=no_provider_or_sender");
        return false;
    }
    // the retry has to be over before the next period begins
    if (_config.period.count() <= 0 || _config.retryDelay.count() <= 0 || _config.retryDelay >= _config.period) {
        LOG_ERROR(status, cfg, "status reporter refused reason=bad_period period_ms={} retry_delay_ms={}",
                  _config.period.count(), _config.retryDelay.count());
        return false;
    }
    _initialized = true;
    return true;
}

bool StatusReporter::start() {
    if (!_initialized || _thread.joinable()) {
        return false;
    }
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _stopRequested = false;
    }
    _thread = std::thread([this]() {
        run();
    });
    LOG_INFO(status, life, "status reporter started senders={} period_ms={} retry_delay_ms={}", _senders.size(),
             _config.period.count(), _config.retryDelay.count());
    return true;
}

void StatusReporter::stop() {
    if (!_thread.joinable()) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(_mutex);
        _stopRequested = true;
    }
    _wake.notify_all();
    _thread.join();
    const status_reporter_counters counters = get_counters();
    LOG_INFO(status, life, "status reporter stopped sent_total={} failed_total={} retry_total={}", counters.sentTotal,
             counters.failedTotal, counters.retryTotal);
}

status_reporter_counters StatusReporter::get_counters() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _counters;
}

void StatusReporter::run() {
    std::vector<size_t> everySender(_senders.size());
    for (size_t index = 0; index < everySender.size(); ++index) {
        everySender[index] = index;
    }

    std::chrono::steady_clock::time_point next = std::chrono::steady_clock::now() + _config.period;
    while (waitUntil(next)) {
        const std::vector<size_t> failed = sendTo(everySender);
        if (!failed.empty()) {
            if (!waitUntil(std::chrono::steady_clock::now() + _config.retryDelay)) {
                break;
            }
            {
                const std::lock_guard<std::mutex> lock(_mutex);
                _counters.retryTotal += 1;
            }
            sendTo(failed);
        }
        // a send that took longer than a period does not cause a burst afterwards
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        next += _config.period;
        while (next <= now) {
            next += _config.period;
        }
    }
}

bool StatusReporter::waitUntil(std::chrono::steady_clock::time_point deadline) {
    std::unique_lock<std::mutex> lock(_mutex);
    return !_wake.wait_until(lock, deadline, [this]() {
        return _stopRequested;
    });
}

std::vector<size_t> StatusReporter::sendTo(const std::vector<size_t>& targets) {
    std::vector<size_t> failed;
    std::string body;
    try {
        body = _provider();
    } catch (const std::exception& error) {
        // no status could be built: nothing goes out in this round
        const std::lock_guard<std::mutex> lock(_mutex);
        _counters.failedTotal += targets.size();
        LOG_WARN(status, tx, "status not built reason={} failed_total={}", error.what(), _counters.failedTotal);
        return targets;
    }

    for (const size_t index : targets) {
        IStatusSender& sender = *_senders[index];
        send_result result;
        try {
            result = sender.send(body);
        } catch (const std::exception& error) {
            // the sender threw: this status is lost for it, the reporter goes on
            result.ok = false;
            result.error = error.what();
        }

        uint64_t failedTotal = 0;
        {
            const std::lock_guard<std::mutex> lock(_mutex);
            if (result.ok) {
                _counters.sentTotal += 1;
            } else {
                _counters.failedTotal += 1;
            }
            failedTotal = _counters.failedTotal;
        }
        if (!result.ok) {
            failed.push_back(index);
            LOG_WARN(status, tx, "status not delivered sender={} reason={} failed_total={}", sender.get_name(),
                     result.error, failedTotal);
        } else if (!_lastSendOk[index]) {
            LOG_INFO(status, tx, "status delivered again sender={}", sender.get_name());
        }
        _lastSendOk[index] = result.ok;
    }
    return failed;
}
