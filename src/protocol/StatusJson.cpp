#include "protocol/StatusJson.h"

#include <cmath>

#include <nlohmann/json.hpp>

#include "model/CaptureLimits.h"

namespace {

// keeps the keys in the order they are written, which is the order of the assignment's example
using json_t = nlohmann::ordered_json;

constexpr size_t TIMESTAMP_LENGTH = 23;
// YYYY-MM-DD HH:MM:SS.mmm, with d for a digit
constexpr const char* TIMESTAMP_PATTERN = "dddd-dd-dd dd:dd:dd.ddd";
// rounding: fps to one decimal, the offset and the sensor values to two (user decision 2026-11-29)
constexpr double FPS_SCALE = 10.0;
constexpr double VALUE_SCALE = 100.0;
// bounds of what a status may claim. they only keep nonsense out; they are not expectations
constexpr double MAX_REPORTED_FPS = 1000.0;
constexpr double MAX_REPORTED_OFFSET_MS = 3600000.0;
constexpr double MAX_SENSOR_MAGNITUDE = 1.0e9;

double roundTo(double value, double scale) {
    return std::round(value * scale) / scale;
}

status_parse_result refuse(const std::string& reason) {
    status_parse_result result;
    result.error = reason;
    return result;
}

bool isTimestamp(const std::string& text) {
    if (text.size() != TIMESTAMP_LENGTH) {
        return false;
    }
    for (size_t index = 0; index < TIMESTAMP_LENGTH; ++index) {
        const bool digit = text[index] >= '0' && text[index] <= '9';
        if (TIMESTAMP_PATTERN[index] == 'd' ? !digit : text[index] != TIMESTAMP_PATTERN[index]) {
            return false;
        }
    }
    return true;
}

bool readNumber(const json_t& object, const char* key, double low, double high, double& value) {
    if (!object.contains(key) || !object.at(key).is_number()) {
        return false;
    }
    const double read = object.at(key).get<double>();
    if (!std::isfinite(read) || read < low || read > high) {
        return false;
    }
    value = read;
    return true;
}

bool readCount(const json_t& object, const char* key, uint64_t& value) {
    if (!object.contains(key) || !object.at(key).is_number_unsigned()) {
        return false;
    }
    value = object.at(key).get<uint64_t>();
    return true;
}

}  // namespace

const char* toText(collector_state state) {
    return state == collector_state::running ? "running" : "stopped";
}

std::string toStatusJson(const collector_status& status, const std::string& receivedAt) {
    json_t document;
    document["collector_id"] = status.collectorId;
    document["timestamp"] = status.timestamp;
    if (!receivedAt.empty()) {
        document["received_at"] = receivedAt;
    }
    document["state"] = toText(status.state);
    document["target_fps"] = status.targetFps;

    json_t channels = json_t::array();
    for (const channel_report& channel : status.channels) {
        json_t entry;
        entry["id"] = channel.id;
        entry["fps"] = roundTo(channel.fps, FPS_SCALE);
        entry["queue_length"] = channel.queueLength;
        entry["storing"] = channel.storing;
        entry["write_failures"] = channel.writeFailures;
        channels.push_back(entry);
    }
    document["channel_status"] = channels;

    json_t sync;
    sync["max_offset_ms"] = roundTo(status.maxOffsetMs, VALUE_SCALE);
    sync["locked"] = status.locked;
    document["sync_status"] = sync;

    if (status.sensor.has_value()) {
        json_t sensor;
        sensor["temperature"] = roundTo(status.sensor->temperature, VALUE_SCALE);
        sensor["humidity"] = roundTo(status.sensor->humidity, VALUE_SCALE);
        sensor["acceleration"] = roundTo(status.sensor->acceleration, VALUE_SCALE);
        document["sensor_status"] = sensor;
    } else {
        document["sensor_status"] = nullptr;
    }

    document["stored_files"] = status.storedFiles;

    document["rejected_sets"] = status.rejectedSets;
    document["dropped_frames"] = status.droppedFrames;
    document["dropped_packets"] = status.droppedPackets;
    return document.dump();
}

status_parse_result parseStatusJson(const std::string& text) {
    collector_status status;
    try {
        const json_t document = json_t::parse(text);
        if (!document.is_object()) {
            return refuse("the top level must be an object");
        }

        if (!document.contains("collector_id") || !document.at("collector_id").is_string()) {
            return refuse("collector_id must be a string");
        }
        status.collectorId = document.at("collector_id").get<std::string>();
        if (!isValidCollectorId(status.collectorId)) {
            return refuse("collector_id must be 1 to 64 characters of letters, digits, '_' or '-'");
        }

        if (!document.contains("timestamp") || !document.at("timestamp").is_string()) {
            return refuse("timestamp must be a string");
        }
        status.timestamp = document.at("timestamp").get<std::string>();
        if (!isTimestamp(status.timestamp)) {
            return refuse("timestamp must be YYYY-MM-DD HH:MM:SS.mmm");
        }

        if (!document.contains("state") || !document.at("state").is_string()) {
            return refuse("state must be a string");
        }
        const std::string state = document.at("state").get<std::string>();
        if (state == "running") {
            status.state = collector_state::running;
        } else if (state == "stopped") {
            status.state = collector_state::stopped;
        } else {
            return refuse("state must be running or stopped");
        }

        if (!document.contains("target_fps") || !document.at("target_fps").is_number_integer()) {
            return refuse("target_fps must be an integer");
        }
        const int64_t targetFps = document.at("target_fps").get<int64_t>();
        if (targetFps < MIN_CAPTURE_FPS || targetFps > MAX_CAPTURE_FPS) {
            return refuse("target_fps must be between 20 and 30");
        }
        status.targetFps = static_cast<int>(targetFps);

        if (!document.contains("channel_status") || !document.at("channel_status").is_array()) {
            return refuse("channel_status must be an array");
        }
        const json_t& channels = document.at("channel_status");
        if (!isValidChannelCount(channels.size())) {
            return refuse("channel_status must have 3 or 4 entries");
        }
        for (const json_t& entry : channels) {
            if (!entry.is_object()) {
                return refuse("channel_status[] must be an object");
            }
            channel_report channel;
            uint64_t id = 0;
            if (!readCount(entry, "id", id) || id >= MAX_CHANNEL_COUNT) {
                return refuse("channel_status[].id must be between 0 and 3");
            }
            channel.id = static_cast<size_t>(id);
            if (!readNumber(entry, "fps", 0.0, MAX_REPORTED_FPS, channel.fps)) {
                return refuse("channel_status[].fps must be a number between 0 and 1000");
            }
            if (!readCount(entry, "queue_length", channel.queueLength)) {
                return refuse("channel_status[].queue_length must be an unsigned integer");
            }
            // both are absent in a status of a collector built before they existed: such a
            // channel counts as storing without a failure. a present field is checked
            if (entry.contains("storing")) {
                if (!entry.at("storing").is_boolean()) {
                    return refuse("channel_status[].storing must be a boolean");
                }
                channel.storing = entry.at("storing").get<bool>();
            }
            if (entry.contains("write_failures") && !readCount(entry, "write_failures", channel.writeFailures)) {
                return refuse("channel_status[].write_failures must be an unsigned integer");
            }
            status.channels.push_back(channel);
        }

        if (!document.contains("sync_status") || !document.at("sync_status").is_object()) {
            return refuse("sync_status must be an object");
        }
        const json_t& sync = document.at("sync_status");
        if (!readNumber(sync, "max_offset_ms", 0.0, MAX_REPORTED_OFFSET_MS, status.maxOffsetMs)) {
            return refuse("sync_status.max_offset_ms must be a number that is not negative");
        }
        if (!sync.contains("locked") || !sync.at("locked").is_boolean()) {
            return refuse("sync_status.locked must be a boolean");
        }
        status.locked = sync.at("locked").get<bool>();

        if (!document.contains("sensor_status")) {
            return refuse("sensor_status must be an object or null");
        }
        const json_t& sensor = document.at("sensor_status");
        if (sensor.is_object()) {
            sensor_sample sample;
            if (!readNumber(sensor, "temperature", -MAX_SENSOR_MAGNITUDE, MAX_SENSOR_MAGNITUDE, sample.temperature) ||
                !readNumber(sensor, "humidity", -MAX_SENSOR_MAGNITUDE, MAX_SENSOR_MAGNITUDE, sample.humidity) ||
                !readNumber(sensor, "acceleration", -MAX_SENSOR_MAGNITUDE, MAX_SENSOR_MAGNITUDE, sample.acceleration)) {
                return refuse("sensor_status must hold the numbers temperature, humidity and acceleration");
            }
            status.sensor = sample;
        } else if (!sensor.is_null()) {
            return refuse("sensor_status must be an object or null");
        }

        if (!document.contains("stored_files") || !document.at("stored_files").is_array()) {
            return refuse("stored_files must be an array");
        }
        const json_t& files = document.at("stored_files");
        if (files.size() > MAX_REPORTED_FILES) {
            return refuse("stored_files must have at most 16 entries");
        }
        for (const json_t& entry : files) {
            if (!entry.is_string()) {
                return refuse("stored_files[] must be a string");
            }
            const std::string name = entry.get<std::string>();
            if (name.empty() || name.size() > MAX_REPORTED_FILE_NAME_LENGTH) {
                return refuse("stored_files[] must be 1 to 255 characters");
            }
            status.storedFiles.push_back(name);
        }

        if (!readCount(document, "rejected_sets", status.rejectedSets) ||
            !readCount(document, "dropped_frames", status.droppedFrames) ||
            !readCount(document, "dropped_packets", status.droppedPackets)) {
            return refuse("rejected_sets, dropped_frames and dropped_packets must be unsigned integers");
        }
    } catch (const nlohmann::json::exception& error) {
        return refuse(std::string("invalid status: ") + error.what());
    }

    status_parse_result result;
    result.status = std::move(status);
    return result;
}
