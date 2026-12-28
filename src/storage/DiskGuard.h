#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>

// how full the disk is, in percent of its size. nothing when it could not be read
using disk_usage_probe_t = std::function<std::optional<int>()>;

/**
 * @brief the usage of the disk a folder is on: (size - space this process may use) / size
 * @return 0 to 100, or nothing when the operating system did not tell. calls block
 */
std::optional<int> readDiskUsagePercent(const std::filesystem::path& folder);

/**
 * @brief tells whether a new file may be opened, so that storing stops before the disk is full
 *
 * design document 4.23. once the usage was seen at the limit or above, the answer stays no for
 * the life of the guard: a new one is made on every start. the video files and the sensor files
 * of one session ask the same guard, the store thread and the sensor thread. the state is one
 * flag that is only ever set, so no lock is needed. the probe blocks: both threads are the
 * dedicated threads of their file I/O
 */
class DiskGuard {
public:
    /**
     * @param stopPercent usage from which no new file is opened, 1 to 100. 0 turns the guard off
     * @param probe reads the usage. empty: the guard allows everything
     */
    DiskGuard(int stopPercent, disk_usage_probe_t probe);

    DiskGuard(const DiskGuard&) = delete;
    DiskGuard& operator=(const DiskGuard&) = delete;

    /**
     * @brief asked right before a file is opened
     * @return false when the usage is at the limit, now or at an earlier call
     */
    bool allowsNewFile();

    /**
     * @return true once a call found the usage at the limit
     */
    bool isStopped() const;

    int get_stop_percent() const;

    /**
     * @return the usage the last probe read, or nothing when it never read one
     */
    std::optional<int> get_last_usage_percent() const;

private:
    static constexpr int UNKNOWN_USAGE = -1;

    int _stopPercent;
    disk_usage_probe_t _probe;
    std::atomic<bool> _isStopped;
    std::atomic<bool> _isProbeFailureLogged;
    std::atomic<int> _lastUsagePercent;
};
