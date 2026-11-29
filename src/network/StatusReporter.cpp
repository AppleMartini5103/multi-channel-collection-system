#include "network/StatusReporter.h"

#include <exception>
#include <utility>

#include "util/log/Logger.h"

StatusReporter::StatusReporter(const status_reporter_config& config, status_provider_t provider,
                               std::unique_ptr<IStatusSender> sender)
    : _config(config)
    , _provider(std::move(provider))
    , _sender(std::move(sender))
    , _stopRequested(false)
    , _lastSendOk(true)
    , _initialized(false) {
}

StatusReporter::~StatusReporter() {
    stop();
}

const char* StatusReporter::get_name() const {
    return "status_reporter";
}

bool StatusReporter::initialize() {
    if (!_provider || _sender == nullptr) {
        LOG_ERROR(http, cfg, "status reporter refused reason=no_provider_or_sender");
        return false;
    }
    // the retry has to be over before the next period begins
    if (_config.period.count() <= 0 || _config.retryDelay.count() <= 0 || _config.retryDelay >= _config.period) {
        LOG_ERROR(http, cfg, "status reporter refused reason=bad_period period_ms={} retry_delay_ms={}",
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
    LOG_INFO(http, life, "status reporter started sender={} period_ms={} retry_delay_ms={}", _sender->get_name(),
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
    LOG_INFO(http, life, "status reporter stopped sent_total={} failed_total={} retry_total={}", counters.sentTotal,
             counters.failedTotal, counters.retryTotal);
}

status_reporter_counters StatusReporter::get_counters() const {
    const std::lock_guard<std::mutex> lock(_mutex);
    return _counters;
}

void StatusReporter::run() {
    std::chrono::steady_clock::time_point next = std::chrono::steady_clock::now() + _config.period;
    while (waitUntil(next)) {
        if (!sendOnce()) {
            if (!waitUntil(std::chrono::steady_clock::now() + _config.retryDelay)) {
                break;
            }
            {
                const std::lock_guard<std::mutex> lock(_mutex);
                _counters.retryTotal += 1;
            }
            sendOnce();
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

bool StatusReporter::sendOnce() {
    send_result result;
    try {
        result = _sender->send(_provider());
    } catch (const std::exception& error) {
        // the provider or the sender threw: this status is lost, the reporter goes on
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
        LOG_WARN(http, tx, "status not delivered sender={} reason={} failed_total={}", _sender->get_name(),
                 result.error, failedTotal);
    } else if (!_lastSendOk) {
        LOG_INFO(http, tx, "status delivered again sender={}", _sender->get_name());
    }
    _lastSendOk = result.ok;
    return result.ok;
}
