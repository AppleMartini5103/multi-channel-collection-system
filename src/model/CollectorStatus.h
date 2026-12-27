#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "model/SensorSample.h"

// longest collector id. it becomes part of a folder name and travels in every status
constexpr size_t MAX_COLLECTOR_ID_LENGTH = 64;

// how many stored files a status names: the latest 16 (user decision 2026-11-29)
constexpr size_t MAX_REPORTED_FILES = 16;
// longest file name a status may carry. a bound chosen by the implementation
constexpr size_t MAX_REPORTED_FILE_NAME_LENGTH = 255;

/**
 * @return true when the id is 1 to 64 characters of letters, digits, '_' or '-'
 */
inline bool isValidCollectorId(const std::string& id) {
    if (id.empty() || id.size() > MAX_COLLECTOR_ID_LENGTH) {
        return false;
    }
    for (const char character : id) {
        const bool allowed = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                             (character >= '0' && character <= '9') || character == '_' || character == '-';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

enum class collector_state {
    running,
    stopped
};

struct channel_report {
    size_t id = 0;
    double fps = 0.0;          // frames captured per second since the previous status
    uint64_t queueLength = 0;  // frames of this channel waiting for the encode stage, right now
    // false from a failed write until the channel is stored again (design 4.16, user decision 2026-12-27)
    bool storing = true;
    uint64_t writeFailures = 0;  // packets of this channel that were not stored, since the start
};

// what the collector reports to the server and the broker (assignment 3.4, user decision 2026-11-29).
// "since the previous status" values cover the time between two builds of this structure
struct collector_status {
    std::string collectorId;
    std::string timestamp;  // local time the status was built, YYYY-MM-DD HH:MM:SS.mmm
    collector_state state = collector_state::stopped;
    int targetFps = 0;
    std::vector<channel_report> channels;
    double maxOffsetMs = 0.0;              // worst timestamp difference between channels since the previous status
    bool locked = false;                   // true when sets were verified since the previous status and none failed
    std::optional<sensor_sample> sensor;   // latest reading; absent when there is none
    std::vector<std::string> storedFiles;  // latest closed files as "session folder/file", oldest first
    uint64_t rejectedSets = 0;             // sets not encoded since the start: over the tolerance or incomplete
    uint64_t droppedFrames = 0;            // frames dropped by the full frame queue since the start
    uint64_t droppedPackets = 0;           // packets dropped by the full packet queue since the start
};
