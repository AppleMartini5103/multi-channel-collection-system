#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "model/SegmentCutMode.h"
#include "model/ValueRange.h"

enum class sensor_source_type {
    simulated,
    csv
};

enum class channel_source_type {
    file,
    webcam,
    network
};

enum class encoder_backend {
    x264,   // libx264 called directly
    ffmpeg  // libx264 called through libavcodec
};

enum class camera_backend {
    opencv,  // OpenCV VideoCapture
    ccap     // ccap
};

struct channel_config {
    channel_source_type type = channel_source_type::file;
    // webcam only: the library that reads the camera (user decision 2026-12-06). the default is the one used so far
    camera_backend backend = camera_backend::opencv;
    std::string path;   // file path, device index or stream address, depending on the type
    bool loop = false;  // file only: start again at the end of the file
};

enum class http_client_kind {
    httplib,  // cpp-httplib, HttpStatusSender
    curl      // libcurl, CurlStatusSender
};

// the queue between the stages of the pipeline. user decision 2026-12-27
enum class queue_backend {
    mutex,     // std::mutex and std::condition_variable, StageQueue
    lock_free  // LockFreeStageQueue
};

// how a capture thread waits for its tick. user decision 2026-12-27
enum class tick_wait {
    spin,  // awake from shortly before the tick, holding its core. the way used so far
    sleep  // asleep until the tick is released
};

// what happens to a set the sync verdict rejects. user decision 2026-12-27
enum class rejected_set {
    drop,  // not encoded: the assignment asks for the verdict before the encoding
    store  // stored all the same and listed in unlocked.csv
};

// the defaults of app_config. user decision 2026-11-28 unless a line says otherwise
constexpr int DEFAULT_FPS = 30;
constexpr uint64_t DEFAULT_SEGMENT_SECONDS = 180;
constexpr int DEFAULT_DISK_USAGE_STOP_PERCENT = 90;  // user decision 2026-12-28
constexpr size_t DEFAULT_QUEUE_PACKETS = 64;         // provisional until the benchmark, user decision 2026-11-29
constexpr int64_t DEFAULT_DRAIN_LIMIT_MS = 30000;
constexpr int64_t DEFAULT_STATUS_PERIOD_S = 20;
constexpr int64_t DEFAULT_STATUS_CONNECT_TIMEOUT_MS = 3000;
constexpr int64_t DEFAULT_STATUS_READ_TIMEOUT_MS = 3000;
constexpr int64_t DEFAULT_STATUS_RETRY_DELAY_S = 10;
constexpr int64_t DEFAULT_SENSOR_PERIOD_MS = 100;
constexpr double DEFAULT_TEMPERATURE_MIN = -40.0;  // degrees Celsius assumed
constexpr double DEFAULT_TEMPERATURE_MAX = 85.0;
constexpr double DEFAULT_ACCELERATION_MAX = 19.6;  // metres per second squared assumed. the minimum is its negative

// the fields follow the sections of the settings file, not the order that would pack them tightest:
// there is one object of this type in the process
// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding) kept in the order of the settings file
struct app_config {
    std::string collectorId = "collector01";
    int fps = DEFAULT_FPS;
    // one thread decodes 1080p at 440 frames a second and kept up with three 1080p RTSP streams;
    // more threads changed neither the CPU nor the misses and cost memory (docs/experiments 16)
    int decoderThreads = 1;
    std::chrono::milliseconds releaseWaitLimit{8};  // the release of a tick waits this long for a late channel
    tick_wait tickWait = tick_wait::spin;
    // pictures a file channel decodes ahead of its ticks. 0 reads at the tick as before (user decision 2026-12-01)
    size_t readAheadFrames = 4;
    // pictures a camera or a stream channel holds back so that a late one costs no tick. 0 turns it off
    // (user decision 2026-12-06)
    size_t jitterBufferFrames = 3;
    std::vector<channel_config> channels;
    std::string encoderPreset = "veryfast";  // provisional until the benchmark, user decision 2026-11-29
    bool encoderZeroLatency = false;
    // the way the encoder library is called (user decision 2026-12-06). the default is the one used so far
    encoder_backend encoderBackend = encoder_backend::x264;
    int encoderThreads = 0;
    std::filesystem::path outputDir = "output";
    uint64_t segmentSeconds = DEFAULT_SEGMENT_SECONDS;
    segment_cut_mode cutMode = segment_cut_mode::force_keyframe;
    // disk usage in percent from which no new file is opened. 0 turns it off (user decision 2026-12-28)
    int diskUsageStopPercent = DEFAULT_DISK_USAGE_STOP_PERCENT;
    size_t queueFrameSets = 8;  // provisional until the benchmark, user decision 2026-11-29
    size_t queuePackets = DEFAULT_QUEUE_PACKETS;
    queue_backend queueBackend = queue_backend::mutex;  // the assignment asks for this one
    rejected_set rejectedSet = rejected_set::drop;
    std::chrono::milliseconds drainLimit{DEFAULT_DRAIN_LIMIT_MS};
    // status report (assignment 3.4). keys: user decision 2026-11-29
    std::string statusServerUrl;  // http://host[:port]. empty: the status is not sent
    // which HTTP library sends the status (user decision 2026-12-06). the default is curl (user decision 2026-12-24)
    http_client_kind statusHttpClient = http_client_kind::curl;
    std::chrono::seconds statusPeriod{DEFAULT_STATUS_PERIOD_S};
    std::chrono::milliseconds statusConnectTimeout{DEFAULT_STATUS_CONNECT_TIMEOUT_MS};
    std::chrono::milliseconds statusReadTimeout{DEFAULT_STATUS_READ_TIMEOUT_MS};
    std::chrono::seconds statusRetryDelay{DEFAULT_STATUS_RETRY_DELAY_S};
    // MQTT (assignment 3.5). keys: user decision 2026-11-29
    std::string mqttBrokerUrl;  // tcp://host[:port]. empty: MQTT is not used
    std::string mqttClientId;   // the collector id unless the file names one
    std::string mqttStatusTopic = "video/status";
    std::string mqttControlTopic = "video/control";
    // TLS (user decision 2026-11-30): the CA the status server and the broker are verified against.
    // required when an address is https:// or ssl://
    std::filesystem::path tlsCaFile;
    // sensors (assignment overview, 3.1). keys: user decision 2026-11-29. period and ranges: 2026-11-28
    sensor_source_type sensorType = sensor_source_type::simulated;
    std::filesystem::path sensorPath;  // csv only
    bool sensorLoop = true;            // csv only: start again at the end of the file
    std::chrono::milliseconds sensorPeriod{DEFAULT_SENSOR_PERIOD_MS};
    uint32_t sensorSeed = 1;                                                          // simulated only
    value_range sensorTemperature{DEFAULT_TEMPERATURE_MIN, DEFAULT_TEMPERATURE_MAX};  // simulated only
    value_range sensorHumidity{0.0, 100.0};  // simulated only. percent relative humidity assumed
    value_range sensorAcceleration{-DEFAULT_ACCELERATION_MAX, DEFAULT_ACCELERATION_MAX};  // simulated only
};

// largest camera index a webcam channel may name. a bound chosen by the implementation
constexpr int MAX_WEBCAM_INDEX = 63;

/**
 * @brief reads the device index a webcam channel carries in its path
 * @return nothing when the text is not a
 * number between 0 and MAX_WEBCAM_INDEX
 */
std::optional<int> parseWebcamIndex(const std::string& text);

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
