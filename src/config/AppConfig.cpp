#include "config/AppConfig.h"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <sstream>
#include <string_view>
#include <system_error>

#include <nlohmann/json.hpp>

#include "model/CaptureLimits.h"
#include "model/CollectorStatus.h"
#include "util/ServerUrl.h"

namespace {

// bounds of what the file may ask for. they keep a typing mistake from turning into
// thousands of threads or gigabytes of queue; they are not tuning advice
constexpr uintmax_t MAX_CONFIG_FILE_BYTES = 1048576;  // 1 MiB
constexpr int MAX_THREADS = 64;
// the release of a tick may wait at most half of the shortest capture period (33.3 ms at 30 fps),
// so that the next tick is still armed on time
constexpr int64_t MAX_RELEASE_WAIT_MS = 16;
// the ceiling of the setting (user decision 2026-12-06). measured: 11.9 MB a picture over four 1080p
// channels, 94 MB at 8. the longest file read seen was 51 ms, less than two pictures
constexpr int64_t MAX_READ_AHEAD_FRAMES = 8;
// the ceiling of the setting, the same as for the read-ahead (user decision 2026-12-06). every picture
// held delays the channel by one period: 8 are 0.27 s at 30 fps
constexpr int64_t MAX_JITTER_BUFFER_FRAMES = 8;
constexpr uint64_t MAX_SEGMENT_SECONDS = 86400;  // one day
constexpr int64_t MAX_DISK_USAGE_PERCENT = 100;
constexpr size_t MAX_QUEUE_FRAME_SETS = 1024;
constexpr size_t MAX_QUEUE_PACKETS = 65536;
constexpr int64_t MAX_DRAIN_LIMIT_MS = 600000;  // ten minutes
constexpr int64_t MAX_HTTP_TIMEOUT_MS = 60000;  // one minute
// assignment 3.4: "HTTP POST every 20 to 30 seconds"
constexpr int64_t MIN_STATUS_PERIOD_S = 20;
constexpr int64_t MAX_STATUS_PERIOD_S = 30;
// bounds of the sensor read period, chosen by the implementation: faster than 10 ms is not a
// sensor log any more, slower than a minute leaves the status without a fresh reading
constexpr int64_t MIN_SENSOR_PERIOD_MS = 10;
constexpr int64_t MAX_SENSOR_PERIOD_MS = 60000;
// largest magnitude a simulated value may be configured to
constexpr double MAX_SENSOR_MAGNITUDE = 1.0e6;

using json_t = nlohmann::json;

config_load_result refuse(const std::string& reason) {
    config_load_result result;
    result.error = reason;
    return result;
}

bool parseSourceType(const std::string& text, channel_source_type& type) {
    if (text == "file") {
        type = channel_source_type::file;
    } else if (text == "webcam") {
        type = channel_source_type::webcam;
    } else if (text == "network") {
        type = channel_source_type::network;
    } else {
        return false;
    }
    return true;
}

bool parseEncoderBackend(const std::string& text, encoder_backend& backend) {
    if (text == "x264") {
        backend = encoder_backend::x264;
    } else if (text == "ffmpeg") {
        backend = encoder_backend::ffmpeg;
    } else {
        return false;
    }
    return true;
}

bool parseCameraBackend(const std::string& text, camera_backend& backend) {
    if (text == "opencv") {
        backend = camera_backend::opencv;
    } else if (text == "ccap") {
        backend = camera_backend::ccap;
    } else {
        return false;
    }
    return true;
}

bool parseCutMode(const std::string& text, segment_cut_mode& mode) {
    if (text == "force_keyframe") {
        mode = segment_cut_mode::force_keyframe;
    } else if (text == "plain_cut") {
        mode = segment_cut_mode::plain_cut;
    } else {
        return false;
    }
    return true;
}

// reads { "min": a, "max": b } of a sensor value. a missing key keeps its default
bool readRange(const json_t& sensor, const char* name, value_range& range) {
    if (!sensor.contains(name)) {
        return true;
    }
    const json_t& entry = sensor.at(name);
    if (!entry.is_object()) {
        return false;
    }
    range.minimum = entry.value("min", range.minimum);
    range.maximum = entry.value("max", range.maximum);
    return range.minimum <= range.maximum && range.minimum >= -MAX_SENSOR_MAGNITUDE &&
           range.maximum <= MAX_SENSOR_MAGNITUDE;
}

// the first key of the object that is not in the list, as "prefix.key". a key that is not known is
// refused instead of ignored: a misspelt key would otherwise run with its default and say nothing
// (user decision 2026-12-27)
std::optional<std::string> findUnknownKey(const json_t& object, const std::string& prefix,
                                          std::initializer_list<std::string_view> known) {
    if (!object.is_object()) {
        return std::nullopt;
    }
    for (const auto& item : object.items()) {
        if (std::find(known.begin(), known.end(), item.key()) == known.end()) {
            return prefix.empty() ? item.key() : prefix + "." + item.key();
        }
    }
    return std::nullopt;
}

config_load_result refuseUnknownKey(const std::string& name) {
    return refuse("unknown key " + name);
}

// the section of the document with this name, or an empty object when it is absent
json_t section(const json_t& document, const char* name) {
    if (!document.contains(name)) {
        return json_t::object();
    }
    return document.at(name);
}

}  // namespace

std::optional<int> parseWebcamIndex(const std::string& text) {
    int index = 0;
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const std::from_chars_result result = std::from_chars(begin, end, index);
    if (text.empty() || result.ec != std::errc() || result.ptr != end || index < 0 || index > MAX_WEBCAM_INDEX) {
        return std::nullopt;
    }
    return index;
}

config_load_result parseAppConfig(const std::string& text) {
    app_config config;
    try {
        const json_t document = json_t::parse(text);
        if (!document.is_object()) {
            return refuse("the top level must be an object");
        }

        if (const std::optional<std::string> unknown =
                findUnknownKey(document, "",
                               {"collector_id", "capture", "encoder", "storage", "queue", "sync", "shutdown", "status",
                                "mqtt", "tls", "sensor"})) {
            return refuseUnknownKey(*unknown);
        }
        config.collectorId = document.value("collector_id", config.collectorId);
        if (!isValidCollectorId(config.collectorId)) {
            return refuse("collector_id must be 1 to 64 characters of letters, digits, '_' or '-'");
        }

        const json_t capture = section(document, "capture");
        if (const std::optional<std::string> unknown =
                findUnknownKey(capture, "capture",
                               {"fps", "decoder_threads", "release_wait_ms", "tick_wait", "read_ahead_frames",
                                "jitter_buffer_frames", "channels"})) {
            return refuseUnknownKey(*unknown);
        }
        config.fps = capture.value("fps", config.fps);
        if (!isValidCaptureFps(config.fps)) {
            return refuse("capture.fps must be between 20 and 30");
        }
        config.decoderThreads = capture.value("decoder_threads", config.decoderThreads);
        if (config.decoderThreads < 1 || config.decoderThreads > MAX_THREADS) {
            return refuse("capture.decoder_threads must be between 1 and 64");
        }
        const int64_t releaseWaitMs =
            capture.value("release_wait_ms", static_cast<int64_t>(config.releaseWaitLimit.count()));
        if (releaseWaitMs < 0 || releaseWaitMs > MAX_RELEASE_WAIT_MS) {
            return refuse("capture.release_wait_ms must be between 0 and 16");
        }
        config.releaseWaitLimit = std::chrono::milliseconds(releaseWaitMs);
        if (capture.contains("tick_wait")) {
            const json_t& tickWait = capture.at("tick_wait");
            if (tickWait.is_string() && tickWait.get<std::string>() == "spin") {
                config.tickWait = tick_wait::spin;
            } else if (tickWait.is_string() && tickWait.get<std::string>() == "sleep") {
                config.tickWait = tick_wait::sleep;
            } else {
                return refuse("capture.tick_wait must be \"spin\" or \"sleep\"");
            }
        }
        const int64_t readAheadFrames =
            capture.value("read_ahead_frames", static_cast<int64_t>(config.readAheadFrames));
        if (readAheadFrames < 0 || readAheadFrames > MAX_READ_AHEAD_FRAMES) {
            return refuse("capture.read_ahead_frames must be between 0 and 8");
        }
        config.readAheadFrames = static_cast<size_t>(readAheadFrames);
        const int64_t jitterBufferFrames =
            capture.value("jitter_buffer_frames", static_cast<int64_t>(config.jitterBufferFrames));
        if (jitterBufferFrames < 0 || jitterBufferFrames > MAX_JITTER_BUFFER_FRAMES) {
            return refuse("capture.jitter_buffer_frames must be between 0 and 8");
        }
        config.jitterBufferFrames = static_cast<size_t>(jitterBufferFrames);
        if (!capture.contains("channels") || !capture.at("channels").is_array()) {
            return refuse("capture.channels must be an array");
        }
        const json_t& channels = capture.at("channels");
        if (!isValidChannelCount(channels.size())) {
            return refuse("capture.channels must have 3 or 4 entries");
        }
        for (const json_t& entry : channels) {
            if (const std::optional<std::string> unknown =
                    findUnknownKey(entry, "capture.channels[]", {"type", "path", "loop", "backend"})) {
                return refuseUnknownKey(*unknown);
            }
            channel_config channel;
            if (!parseSourceType(entry.value("type", std::string("file")), channel.type)) {
                return refuse("capture.channels[].type must be file, webcam or network");
            }
            channel.path = entry.value("path", std::string());
            if (channel.path.empty()) {
                return refuse("capture.channels[].path must not be empty");
            }
            if (channel.type == channel_source_type::network && !isValidStreamUrl(channel.path)) {
                return refuse("capture.channels[].path of a network stream must be rtsp://... or http://...");
            }
            if (channel.type == channel_source_type::webcam && !parseWebcamIndex(channel.path).has_value()) {
                return refuse("capture.channels[].path of a webcam must be a device index between 0 and 63");
            }
            if (entry.contains("backend")) {
                if (channel.type != channel_source_type::webcam) {
                    return refuse("capture.channels[].backend is a setting of a webcam channel");
                }
                if (!entry.at("backend").is_string() ||
                    !parseCameraBackend(entry.at("backend").get<std::string>(), channel.backend)) {
                    return refuse("capture.channels[].backend must be opencv or ccap");
                }
            }
            channel.loop = entry.value("loop", false);
            config.channels.push_back(channel);
        }

        const json_t encoder = section(document, "encoder");
        if (const std::optional<std::string> unknown =
                findUnknownKey(encoder, "encoder", {"backend", "preset", "zerolatency", "threads"})) {
            return refuseUnknownKey(*unknown);
        }
        config.encoderPreset = encoder.value("preset", config.encoderPreset);
        if (config.encoderPreset.empty()) {
            return refuse("encoder.preset must not be empty");
        }
        config.encoderZeroLatency = encoder.value("zerolatency", config.encoderZeroLatency);
        if (encoder.contains("backend")) {
            if (!encoder.at("backend").is_string() ||
                !parseEncoderBackend(encoder.at("backend").get<std::string>(), config.encoderBackend)) {
                return refuse("encoder.backend must be x264 or ffmpeg");
            }
        }
        config.encoderThreads = encoder.value("threads", config.encoderThreads);
        if (config.encoderThreads < 0 || config.encoderThreads > MAX_THREADS) {
            return refuse("encoder.threads must be between 0 and 64");
        }

        const json_t storage = section(document, "storage");
        if (const std::optional<std::string> unknown = findUnknownKey(
                storage, "storage", {"output_dir", "segment_seconds", "cut_mode", "disk_usage_stop_percent"})) {
            return refuseUnknownKey(*unknown);
        }
        const std::string outputDir = storage.value("output_dir", config.outputDir.string());
        if (outputDir.empty()) {
            return refuse("storage.output_dir must not be empty");
        }
        config.outputDir = outputDir;
        config.segmentSeconds = storage.value("segment_seconds", config.segmentSeconds);
        if (config.segmentSeconds < 1 || config.segmentSeconds > MAX_SEGMENT_SECONDS) {
            return refuse("storage.segment_seconds must be between 1 and 86400");
        }
        if (!parseCutMode(storage.value("cut_mode", std::string(toText(config.cutMode))), config.cutMode)) {
            return refuse("storage.cut_mode must be force_keyframe or plain_cut");
        }
        if (storage.contains("disk_usage_stop_percent")) {
            const json_t& limit = storage.at("disk_usage_stop_percent");
            // read as a 64 bit value first: a number too large for an int must be refused, not cut
            if (!limit.is_number_integer() || limit.get<int64_t>() < 0 ||
                limit.get<int64_t>() > MAX_DISK_USAGE_PERCENT) {
                return refuse("storage.disk_usage_stop_percent must be a whole number between 0 and 100");
            }
            config.diskUsageStopPercent = static_cast<int>(limit.get<int64_t>());
        }

        const json_t queue = section(document, "queue");
        if (const std::optional<std::string> unknown =
                findUnknownKey(queue, "queue", {"backend", "frame_sets", "packets"})) {
            return refuseUnknownKey(*unknown);
        }
        config.queueFrameSets = queue.value("frame_sets", config.queueFrameSets);
        if (config.queueFrameSets < 1 || config.queueFrameSets > MAX_QUEUE_FRAME_SETS) {
            return refuse("queue.frame_sets must be between 1 and 1024");
        }
        config.queuePackets = queue.value("packets", config.queuePackets);
        if (config.queuePackets < 1 || config.queuePackets > MAX_QUEUE_PACKETS) {
            return refuse("queue.packets must be between 1 and 65536");
        }
        if (queue.contains("backend")) {
            const json_t& backend = queue.at("backend");
            if (backend.is_string() && backend.get<std::string>() == "mutex") {
                config.queueBackend = queue_backend::mutex;
            } else if (backend.is_string() && backend.get<std::string>() == "lock_free") {
                config.queueBackend = queue_backend::lock_free;
            } else {
                return refuse("queue.backend must be \"mutex\" or \"lock_free\"");
            }
        }

        const json_t sync = section(document, "sync");
        if (const std::optional<std::string> unknown = findUnknownKey(sync, "sync", {"rejected_set"})) {
            return refuseUnknownKey(*unknown);
        }
        if (sync.contains("rejected_set")) {
            const json_t& rejectedSet = sync.at("rejected_set");
            if (rejectedSet.is_string() && rejectedSet.get<std::string>() == "drop") {
                config.rejectedSet = rejected_set::drop;
            } else if (rejectedSet.is_string() && rejectedSet.get<std::string>() == "store") {
                config.rejectedSet = rejected_set::store;
            } else {
                return refuse("sync.rejected_set must be \"drop\" or \"store\"");
            }
        }

        const json_t shutdown = section(document, "shutdown");
        if (const std::optional<std::string> unknown = findUnknownKey(shutdown, "shutdown", {"drain_limit_ms"})) {
            return refuseUnknownKey(*unknown);
        }
        const int64_t drainLimitMs = shutdown.value("drain_limit_ms", static_cast<int64_t>(config.drainLimit.count()));
        if (drainLimitMs < 0 || drainLimitMs > MAX_DRAIN_LIMIT_MS) {
            return refuse("shutdown.drain_limit_ms must be between 0 and 600000");
        }
        config.drainLimit = std::chrono::milliseconds(drainLimitMs);

        const json_t status = section(document, "status");
        if (const std::optional<std::string> unknown = findUnknownKey(
                status, "status",
                {"server_url", "http_client", "period_s", "connect_timeout_ms", "read_timeout_ms", "retry_delay_s"})) {
            return refuseUnknownKey(*unknown);
        }
        config.statusServerUrl = status.value("server_url", config.statusServerUrl);
        if (!config.statusServerUrl.empty() && !parseServerUrl(config.statusServerUrl).has_value()) {
            return refuse("status.server_url must be empty, http://host[:port] or https://host[:port]");
        }
        if (status.contains("http_client")) {
            // a name of the list or nothing: a typing mistake must not fall back to the default silently
            const json_t& client = status.at("http_client");
            if (client.is_string() && client.get<std::string>() == "httplib") {
                config.statusHttpClient = http_client_kind::httplib;
            } else if (client.is_string() && client.get<std::string>() == "curl") {
                config.statusHttpClient = http_client_kind::curl;
            } else {
                return refuse("status.http_client must be \"httplib\" or \"curl\"");
            }
        }
        const int64_t periodS = status.value("period_s", static_cast<int64_t>(config.statusPeriod.count()));
        if (periodS < MIN_STATUS_PERIOD_S || periodS > MAX_STATUS_PERIOD_S) {
            return refuse("status.period_s must be between 20 and 30");
        }
        config.statusPeriod = std::chrono::seconds(periodS);
        const int64_t connectMs =
            status.value("connect_timeout_ms", static_cast<int64_t>(config.statusConnectTimeout.count()));
        const int64_t readMs = status.value("read_timeout_ms", static_cast<int64_t>(config.statusReadTimeout.count()));
        if (connectMs < 1 || connectMs > MAX_HTTP_TIMEOUT_MS || readMs < 1 || readMs > MAX_HTTP_TIMEOUT_MS) {
            return refuse("status.connect_timeout_ms and status.read_timeout_ms must be between 1 and 60000");
        }
        config.statusConnectTimeout = std::chrono::milliseconds(connectMs);
        config.statusReadTimeout = std::chrono::milliseconds(readMs);
        const int64_t retryS = status.value("retry_delay_s", static_cast<int64_t>(config.statusRetryDelay.count()));
        // the one retry has to be over before the next period begins
        if (retryS < 1 || retryS >= periodS) {
            return refuse("status.retry_delay_s must be at least 1 and less than status.period_s");
        }
        config.statusRetryDelay = std::chrono::seconds(retryS);

        const json_t mqtt = section(document, "mqtt");
        if (const std::optional<std::string> unknown =
                findUnknownKey(mqtt, "mqtt", {"broker_url", "client_id", "status_topic", "control_topic"})) {
            return refuseUnknownKey(*unknown);
        }
        config.mqttBrokerUrl = mqtt.value("broker_url", config.mqttBrokerUrl);
        if (!config.mqttBrokerUrl.empty() && !parseBrokerUrl(config.mqttBrokerUrl).has_value()) {
            return refuse("mqtt.broker_url must be empty, tcp://host[:port] or ssl://host[:port]");
        }
        config.mqttClientId = mqtt.value("client_id", config.collectorId);
        if (!isValidCollectorId(config.mqttClientId)) {
            return refuse("mqtt.client_id must be 1 to 64 characters of letters, digits, '_' or '-'");
        }
        config.mqttStatusTopic = mqtt.value("status_topic", config.mqttStatusTopic);
        config.mqttControlTopic = mqtt.value("control_topic", config.mqttControlTopic);
        if (!isValidMqttTopic(config.mqttStatusTopic) || !isValidMqttTopic(config.mqttControlTopic)) {
            return refuse("mqtt.status_topic and mqtt.control_topic must be 1 to 128 characters without wildcards");
        }
        if (config.mqttStatusTopic == config.mqttControlTopic) {
            return refuse("mqtt.status_topic and mqtt.control_topic must differ");
        }

        const json_t tls = section(document, "tls");
        if (const std::optional<std::string> unknown = findUnknownKey(tls, "tls", {"ca_file"})) {
            return refuseUnknownKey(*unknown);
        }
        config.tlsCaFile = tls.value("ca_file", std::string());
        const std::optional<server_address> statusServer = parseServerUrl(config.statusServerUrl);
        const std::optional<server_address> broker = parseBrokerUrl(config.mqttBrokerUrl);
        const bool needsCa = (statusServer.has_value() && statusServer->tls) || (broker.has_value() && broker->tls);
        if (needsCa && config.tlsCaFile.empty()) {
            return refuse("tls.ca_file must be set when status.server_url is https or mqtt.broker_url is ssl");
        }

        const json_t sensor = section(document, "sensor");
        if (const std::optional<std::string> unknown = findUnknownKey(
                sensor, "sensor",
                {"type", "path", "loop", "period_ms", "seed", "temperature", "humidity", "acceleration"})) {
            return refuseUnknownKey(*unknown);
        }
        const std::string sensorType = sensor.value("type", std::string("simulated"));
        if (sensorType == "simulated") {
            config.sensorType = sensor_source_type::simulated;
        } else if (sensorType == "csv") {
            config.sensorType = sensor_source_type::csv;
        } else {
            return refuse("sensor.type must be simulated or csv");
        }
        config.sensorPath = sensor.value("path", std::string());
        if (config.sensorType == sensor_source_type::csv && config.sensorPath.empty()) {
            return refuse("sensor.path must not be empty when sensor.type is csv");
        }
        config.sensorLoop = sensor.value("loop", config.sensorLoop);
        const int64_t sensorPeriodMs = sensor.value("period_ms", static_cast<int64_t>(config.sensorPeriod.count()));
        if (sensorPeriodMs < MIN_SENSOR_PERIOD_MS || sensorPeriodMs > MAX_SENSOR_PERIOD_MS) {
            return refuse("sensor.period_ms must be between 10 and 60000");
        }
        config.sensorPeriod = std::chrono::milliseconds(sensorPeriodMs);
        if (sensor.contains("seed") && !sensor.at("seed").is_number_unsigned()) {
            return refuse("sensor.seed must be an unsigned integer");
        }
        config.sensorSeed = sensor.value("seed", config.sensorSeed);
        for (const char* const name : {"temperature", "humidity", "acceleration"}) {
            if (!sensor.contains(name)) {
                continue;
            }
            if (const std::optional<std::string> unknown =
                    findUnknownKey(sensor.at(name), std::string("sensor.") + name, {"min", "max"})) {
                return refuseUnknownKey(*unknown);
            }
        }
        if (!readRange(sensor, "temperature", config.sensorTemperature) ||
            !readRange(sensor, "humidity", config.sensorHumidity) ||
            !readRange(sensor, "acceleration", config.sensorAcceleration)) {
            return refuse("sensor.temperature, sensor.humidity and sensor.acceleration must be { min, max } with "
                          "min <= max");
        }
    } catch (const json_t::exception& error) {
        // a syntax error, a value of the wrong type, or a number outside its type
        return refuse(std::string("invalid configuration: ") + error.what());
    }

    config_load_result result;
    result.config = std::move(config);
    return result;
}

config_load_result loadAppConfig(const std::filesystem::path& path) {
    std::error_code sizeError;
    const uintmax_t size = std::filesystem::file_size(path, sizeError);
    if (sizeError) {
        return refuse("configuration file cannot be read: " + path.string());
    }
    if (size > MAX_CONFIG_FILE_BYTES) {
        return refuse("configuration file is larger than 1 MiB: " + path.string());
    }
    const std::ifstream file(path, std::ios::binary);
    if (!file) {
        return refuse("configuration file cannot be opened: " + path.string());
    }
    std::ostringstream text;
    text << file.rdbuf();
    return parseAppConfig(text.str());
}
