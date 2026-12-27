#include "pipeline/DrainReporter.h"

#include "util/log/Logger.h"

namespace {

constexpr std::chrono::seconds DRAIN_REPORT_PERIOD(1);

}  // namespace

DrainReporter::DrainReporter(const char* stage)
    : _stage(stage)
    , _total(0)
    , _started(false) {
}

void DrainReporter::report(size_t remaining) {
    const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    if (!_started) {
        _started = true;
        _total = remaining + 1;  // the item in hand counts
        _lastReport = now;
        LOG_INFO(app, life, "drain started stage={} queued={}", _stage, _total);
        return;
    }
    if (now - _lastReport < DRAIN_REPORT_PERIOD) {
        return;
    }
    _lastReport = now;
    const size_t done = _total > remaining ? _total - remaining : 0;
    LOG_INFO(app, life, "drain progress stage={} percent={} remaining={}", _stage, done * 100 / _total, remaining);
}
