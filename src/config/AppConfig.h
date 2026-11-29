#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "storage/SegmentWriter.h"

enum class channel_source_type {
    file,
    webcam,
    network
};

struct channel_config {
    channel_source_type type = channel_source_type::file;
    std::string path;   // file path, device index or stream address, depending on the type
    bool loop = false;  // file only: start again at the end of the file
};

// defaults: user decision 2026-11-28 unless a line says otherwise
struct app_config {
    std::string collectorId = "collector01";
    int fps = 30;
    int decoderThreads = 8;  // starting value for 1080p, to be settled by measurement
    std::vector<channel_config> channels;
    std::string encoderPreset = "veryfast";  // provisional until the benchmark, user decision 2026-11-29
    bool encoderZeroLatency = false;
    int encoderThreads = 0;
    std::filesystem::path outputDir = "output";
    uint64_t segmentSeconds = 180;
    segment_cut_mode cutMode = segment_cut_mode::force_keyframe;
    size_t queueFrameSets = 8;  // provisional until the benchmark, user decision 2026-11-29
    size_t queuePackets = 64;   // provisional until the benchmark, user decision 2026-11-29
    std::chrono::milliseconds drainLimit{30000};
    // status report (assignment 3.4). keys: user decision 2026-11-29
    std::string statusServerUrl;  // http://host[:port]. empty: the status is not sent
    std::chrono::seconds statusPeriod{20};
    std::chrono::milliseconds statusConnectTimeout{3000};
    std::chrono::milliseconds statusReadTimeout{3000};
    std::chrono::seconds statusRetryDelay{10};
    // MQTT (assignment 3.5). keys: user decision 2026-11-29
    std::string mqttBrokerUrl;  // tcp://host[:port]. empty: MQTT is not used
    std::string mqttClientId;   // the collector id unless the file names one
    std::string mqttStatusTopic = "video/status";
    std::string mqttControlTopic = "video/control";
};

struct config_load_result {
    std::optional<app_config> config;
    std::string error;  // why the configuration was refused; empty on success
};

/**
 * @brief reads the configuration from JSON text. a missing key keeps its default
 *
 * every value is checked against its allowed range before it is accepted (P3): the file is
 * written by a person and travels between machines
 */
config_load_result parseAppConfig(const std::string& text);

/**
 * @brief reads the configuration file. blocks on file I/O: call before the pipeline starts
 */
config_load_result loadAppConfig(const std::filesystem::path& path);
