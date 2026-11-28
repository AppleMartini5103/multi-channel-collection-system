#include "config/AppConfig.h"

#include <fstream>
#include <sstream>
#include <system_error>

#include <nlohmann/json.hpp>

#include "model/CaptureLimits.h"

namespace {

// bounds of what the file may ask for. they keep a typing mistake from turning into
// thousands of threads or gigabytes of queue; they are not tuning advice
constexpr uintmax_t MAX_CONFIG_FILE_BYTES = 1024 * 1024;
constexpr size_t MAX_COLLECTOR_ID_LENGTH = 64;
constexpr int MAX_THREADS = 64;
constexpr uint64_t MAX_SEGMENT_SECONDS = 24 * 60 * 60;
constexpr size_t MAX_QUEUE_FRAME_SETS = 1024;
constexpr size_t MAX_QUEUE_PACKETS = 65536;
constexpr int64_t MAX_DRAIN_LIMIT_MS = 10 * 60 * 1000;

using json = nlohmann::json;

config_load_result refuse(const std::string& reason) {
    config_load_result result;
    result.error = reason;
    return result;
}

// the collector id becomes part of a folder name: only characters that are safe there
bool isValidCollectorId(const std::string& id) {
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

// the section of the document with this name, or an empty object when it is absent
json section(const json& document, const char* name) {
    if (!document.contains(name)) {
        return json::object();
    }
    return document.at(name);
}

}  // namespace

config_load_result parseAppConfig(const std::string& text) {
    app_config config;
    try {
        const json document = json::parse(text);
        if (!document.is_object()) {
            return refuse("the top level must be an object");
        }

        config.collectorId = document.value("collector_id", config.collectorId);
        if (!isValidCollectorId(config.collectorId)) {
            return refuse("collector_id must be 1 to 64 characters of letters, digits, '_' or '-'");
        }

        const json capture = section(document, "capture");
        config.fps = capture.value("fps", config.fps);
        if (!isValidCaptureFps(config.fps)) {
            return refuse("capture.fps must be between 20 and 30");
        }
        config.decoderThreads = capture.value("decoder_threads", config.decoderThreads);
        if (config.decoderThreads < 1 || config.decoderThreads > MAX_THREADS) {
            return refuse("capture.decoder_threads must be between 1 and 64");
        }
        if (!capture.contains("channels") || !capture.at("channels").is_array()) {
            return refuse("capture.channels must be an array");
        }
        const json& channels = capture.at("channels");
        if (!isValidChannelCount(channels.size())) {
            return refuse("capture.channels must have 3 or 4 entries");
        }
        for (const json& entry : channels) {
            channel_config channel;
            if (!parseSourceType(entry.value("type", std::string("file")), channel.type)) {
                return refuse("capture.channels[].type must be file, webcam or network");
            }
            channel.path = entry.value("path", std::string());
            if (channel.path.empty()) {
                return refuse("capture.channels[].path must not be empty");
            }
            channel.loop = entry.value("loop", false);
            config.channels.push_back(channel);
        }

        const json encoder = section(document, "encoder");
        config.encoderPreset = encoder.value("preset", config.encoderPreset);
        if (config.encoderPreset.empty()) {
            return refuse("encoder.preset must not be empty");
        }
        config.encoderZeroLatency = encoder.value("zerolatency", config.encoderZeroLatency);
        config.encoderThreads = encoder.value("threads", config.encoderThreads);
        if (config.encoderThreads < 0 || config.encoderThreads > MAX_THREADS) {
            return refuse("encoder.threads must be between 0 and 64");
        }

        const json storage = section(document, "storage");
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

        const json queue = section(document, "queue");
        config.queueFrameSets = queue.value("frame_sets", config.queueFrameSets);
        if (config.queueFrameSets < 1 || config.queueFrameSets > MAX_QUEUE_FRAME_SETS) {
            return refuse("queue.frame_sets must be between 1 and 1024");
        }
        config.queuePackets = queue.value("packets", config.queuePackets);
        if (config.queuePackets < 1 || config.queuePackets > MAX_QUEUE_PACKETS) {
            return refuse("queue.packets must be between 1 and 65536");
        }

        const json shutdown = section(document, "shutdown");
        const int64_t drainLimitMs = shutdown.value("drain_limit_ms", static_cast<int64_t>(config.drainLimit.count()));
        if (drainLimitMs < 0 || drainLimitMs > MAX_DRAIN_LIMIT_MS) {
            return refuse("shutdown.drain_limit_ms must be between 0 and 600000");
        }
        config.drainLimit = std::chrono::milliseconds(drainLimitMs);
    } catch (const json::exception& error) {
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
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return refuse("configuration file cannot be opened: " + path.string());
    }
    std::ostringstream text;
    text << file.rdbuf();
    return parseAppConfig(text.str());
}
