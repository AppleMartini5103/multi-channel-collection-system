#include "storage/DiskGuard.h"

#include <cstdint>

#include <system_error>
#include <utility>

#include "util/log/Logger.h"

namespace {

constexpr int FULL_PERCENT = 100;

}  // namespace

std::optional<int> readDiskUsagePercent(const std::filesystem::path& folder) {
    std::error_code error;
    const std::filesystem::space_info space = std::filesystem::space(folder, error);
    // a failed call answers with every field at the largest value
    if (error || space.capacity == 0 || space.capacity == static_cast<std::uintmax_t>(-1) ||
        space.available > space.capacity) {
        return std::nullopt;
    }
    const std::uintmax_t used = space.capacity - space.available;
    // divided first: used * 100 could leave the range on a very large disk
    const std::uintmax_t unit = space.capacity / FULL_PERCENT;
    if (unit == 0) {
        return static_cast<int>(used * FULL_PERCENT / space.capacity);
    }
    const std::uintmax_t percent = used / unit;
    return percent > FULL_PERCENT ? FULL_PERCENT : static_cast<int>(percent);
}

DiskGuard::DiskGuard(int stopPercent, disk_usage_probe_t probe)
    : _stopPercent(stopPercent)
    , _probe(std::move(probe))
    , _isStopped(false)
    , _isProbeFailureLogged(false)
    , _lastUsagePercent(UNKNOWN_USAGE) {
}

bool DiskGuard::allowsNewFile() {
    if (_isStopped.load()) {
        return false;
    }
    if (_stopPercent <= 0 || !_probe) {
        return true;
    }
    const std::optional<int> usage = _probe();
    // the answer comes from outside this class: one out of range is not believed (P3)
    if (!usage.has_value() || *usage < 0 || *usage > FULL_PERCENT) {
        if (!_isProbeFailureLogged.exchange(true)) {
            LOG_WARN(store, sys, "disk usage not read reason=probe_failed limit_percent={}", _stopPercent);
        }
        return true;
    }
    if (_isStopped.load()) {
        // another thread stopped the storing while this one asked the disk
        return false;
    }
    _lastUsagePercent.store(*usage);
    if (*usage < _stopPercent) {
        return true;
    }
    _isStopped.store(true);
    return false;
}

bool DiskGuard::isStopped() const {
    return _isStopped.load();
}

int DiskGuard::get_stop_percent() const {
    return _stopPercent;
}

std::optional<int> DiskGuard::get_last_usage_percent() const {
    const int usage = _lastUsagePercent.load();
    if (usage == UNKNOWN_USAGE) {
        return std::nullopt;
    }
    return usage;
}
