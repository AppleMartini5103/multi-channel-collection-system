#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "source/SimulatedSensorSource.h"
#include "storage/SegmentWriter.h"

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

// defaults: user decision 2026-11-28 unless a line says otherwise
struct app_config {
    std::string collectorId = "collector01";
    int fps = 30;
    // one thread decodes 1080p at 440 frames a second and kept up with three 1080p RTSP streams;
    // more threads changed neither the CPU nor the misses and cost memory (docs/experiments 16)
    int decoderThreads = 1;
    std::chrono::milliseconds releaseWaitLimit{8};  // the release of a tick waits this long for a late channel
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
    uint64_t segmentSeconds = 180;
    segment_cut_mode cutMode = segment_cut_mode::force_keyframe;
    size_t queueFrameSets = 8;                          // provisional until the benchmark, user decision 2026-11-29
    size_t queuePackets = 64;                           // provisional until the benchmark, user decision 2026-11-29
    queue_backend queueBackend = queue_backend::mutex;  // the assignment asks for this one
    std::chrono::milliseconds drainLimit{30000};
    // status report (assignment 3.4). keys: user decision 2026-11-29
    std::string statusServerUrl;  // http://host[:port]. empty: the status is not sent
    // which HTTP library sends the status (user decision 2026-12-06). the default is curl (user decision 2026-12-24)
    http_client_kind statusHttpClient = http_client_kind::curl;
    std::chrono::seconds statusPeriod{20};
    std::chrono::milliseconds statusConnectTimeout{3000};
    std::chrono::milliseconds statusReadTimeout{3000};
    std::chrono::seconds statusRetryDelay{10};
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
    std::chrono::milliseconds sensorPeriod{100};
    uint32_t sensorSeed = 1;                      // simulated only
    value_range sensorTemperature{-40.0, 85.0};   // simulated only. degrees Celsius assumed
    value_range sensorHumidity{0.0, 100.0};       // simulated only. percent relative humidity assumed
    value_range sensorAcceleration{-19.6, 19.6};  // simulated only. metres per second squared assumed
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
