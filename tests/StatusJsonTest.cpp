#include <string>

#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "protocol/StatusJson.h"

namespace {

collector_status makeStatus() {
    collector_status status;
    status.collectorId = "collector01";
    status.timestamp = "2026-11-29 02:10:05.123";
    status.state = collector_state::running;
    status.targetFps = 30;
    for (size_t id = 0; id < 4; ++id) {
        channel_report channel;
        channel.id = id;
        channel.fps = 29.96;
        channel.queueLength = 2;
        status.channels.push_back(channel);
    }
    status.maxOffsetMs = 0.4149;
    status.locked = true;
    status.sensor = sensor_sample{24.512, 60.2, 0.034};
    status.storedFiles = {"collector01_20261129_021005/ch0_20261129_021005.h264",
                          "collector01_20261129_021005/ch1_20261129_021005.h264"};
    status.rejectedSets = 1;
    status.droppedFrames = 2;
    status.droppedPackets = 3;
    return status;
}

// a valid document with one member replaced
std::string withMember(const char* key, const nlohmann::json& value) {
    nlohmann::json document = nlohmann::json::parse(toStatusJson(makeStatus()));
    document[key] = value;
    return document.dump();
}

}  // namespace

TEST_CASE("StatusJson writes the fields of the assignment in order, rounded") {
    const std::string text = toStatusJson(makeStatus());
    REQUIRE(text ==
            R"({"collector_id":"collector01","timestamp":"2026-11-29 02:10:05.123","state":"running","target_fps":30,)"
            R"("channel_status":[{"id":0,"fps":30.0,"queue_length":2,"storing":true,"write_failures":0},)"
            R"({"id":1,"fps":30.0,"queue_length":2,"storing":true,"write_failures":0},)"
            R"({"id":2,"fps":30.0,"queue_length":2,"storing":true,"write_failures":0},)"
            R"({"id":3,"fps":30.0,"queue_length":2,"storing":true,"write_failures":0}],)"
            R"("sync_status":{"max_offset_ms":0.41,"locked":true},)"
            R"("sensor_status":{"temperature":24.51,"humidity":60.2,"acceleration":0.03},)"
            R"("stored_files":["collector01_20261129_021005/ch0_20261129_021005.h264",)"
            R"("collector01_20261129_021005/ch1_20261129_021005.h264"],)"
            R"("rejected_sets":1,"dropped_frames":2,"dropped_packets":3})");
}

TEST_CASE("StatusJson writes null when there is no sensor reading") {
    collector_status status = makeStatus();
    status.sensor.reset();
    const nlohmann::json document = nlohmann::json::parse(toStatusJson(status));
    REQUIRE(document.at("sensor_status").is_null());
}

TEST_CASE("StatusJson adds received_at only when it is given") {
    const nlohmann::json plain = nlohmann::json::parse(toStatusJson(makeStatus()));
    REQUIRE_FALSE(plain.contains("received_at"));
    const nlohmann::json stamped = nlohmann::json::parse(toStatusJson(makeStatus(), "2026-11-29 02:10:05.200"));
    REQUIRE(stamped.at("received_at") == "2026-11-29 02:10:05.200");
}

TEST_CASE("StatusJson reads back what it wrote") {
    const status_parse_result parsed = parseStatusJson(toStatusJson(makeStatus()));
    REQUIRE(parsed.status.has_value());
    const collector_status& status = *parsed.status;
    REQUIRE(status.collectorId == "collector01");
    REQUIRE(status.timestamp == "2026-11-29 02:10:05.123");
    REQUIRE(status.state == collector_state::running);
    REQUIRE(status.targetFps == 30);
    REQUIRE(status.channels.size() == 4);
    REQUIRE(status.channels[3].id == 3);
    REQUIRE(status.channels[3].fps == 30.0);
    REQUIRE(status.channels[3].queueLength == 2);
    REQUIRE(status.maxOffsetMs == 0.41);
    REQUIRE(status.locked);
    REQUIRE(status.sensor.has_value());
    REQUIRE(status.sensor->temperature == 24.51);
    REQUIRE(status.storedFiles.size() == 2);
    REQUIRE(status.storedFiles[1] == "collector01_20261129_021005/ch1_20261129_021005.h264");
    REQUIRE(status.rejectedSets == 1);
    REQUIRE(status.droppedFrames == 2);
    REQUIRE(status.droppedPackets == 3);
}

TEST_CASE("StatusJson accepts a stopped collector without a sensor reading") {
    collector_status status = makeStatus();
    status.state = collector_state::stopped;
    status.sensor.reset();
    status.locked = false;
    status.maxOffsetMs = 0.0;
    const status_parse_result parsed = parseStatusJson(toStatusJson(status));
    REQUIRE(parsed.status.has_value());
    REQUIRE(parsed.status->state == collector_state::stopped);
    REQUIRE_FALSE(parsed.status->sensor.has_value());
}

TEST_CASE("StatusJson refuses text that is not a status object") {
    REQUIRE_FALSE(parseStatusJson("").status.has_value());
    REQUIRE_FALSE(parseStatusJson("{ not json").status.has_value());
    REQUIRE_FALSE(parseStatusJson("[1, 2]").status.has_value());
    const status_parse_result empty = parseStatusJson("{}");
    REQUIRE_FALSE(empty.status.has_value());
    REQUIRE_FALSE(empty.error.empty());
}

TEST_CASE("StatusJson refuses a field of the wrong type or outside its range") {
    REQUIRE_FALSE(parseStatusJson(withMember("collector_id", "../escape")).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("collector_id", 7)).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("timestamp", "2026-11-29T02:10:05")).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("state", "paused")).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("target_fps", 31)).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("target_fps", "30")).status.has_value());
    REQUIRE_FALSE(
        parseStatusJson(withMember("sync_status", {{"max_offset_ms", -1.0}, {"locked", true}})).status.has_value());
    REQUIRE_FALSE(
        parseStatusJson(withMember("sync_status", {{"max_offset_ms", 0.5}, {"locked", "yes"}})).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("sensor_status", {{"temperature", 1.0}})).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("sensor_status", "none")).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("rejected_sets", -1)).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("dropped_frames", 1.5)).status.has_value());
}

TEST_CASE("StatusJson refuses a channel list it cannot trust") {
    nlohmann::json channel = {{"id", 0}, {"fps", 30.0}, {"queue_length", 0}};
    // too few, too many
    REQUIRE_FALSE(
        parseStatusJson(withMember("channel_status", nlohmann::json::array({channel, channel}))).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("channel_status", nlohmann::json(100, channel))).status.has_value());
    // an id outside the channels, a negative rate, an entry that is not an object
    nlohmann::json badId = channel;
    badId["id"] = 4;
    REQUIRE_FALSE(parseStatusJson(withMember("channel_status", nlohmann::json::array({channel, channel, badId})))
                      .status.has_value());
    nlohmann::json badFps = channel;
    badFps["fps"] = -1.0;
    REQUIRE_FALSE(parseStatusJson(withMember("channel_status", nlohmann::json::array({channel, channel, badFps})))
                      .status.has_value());
    REQUIRE_FALSE(
        parseStatusJson(withMember("channel_status", nlohmann::json::array({channel, channel, 5}))).status.has_value());
}

TEST_CASE("StatusJson refuses a file list it cannot trust") {
    REQUIRE(parseStatusJson(withMember("stored_files", nlohmann::json::array())).status.has_value());
    REQUIRE(parseStatusJson(withMember("stored_files", nlohmann::json(16, "a.h264"))).status.has_value());
    // too many, not an array, not strings, an empty or an over-long name
    REQUIRE_FALSE(parseStatusJson(withMember("stored_files", nlohmann::json(17, "a.h264"))).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("stored_files", "a.h264")).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("stored_files", nlohmann::json::array({1, 2}))).status.has_value());
    REQUIRE_FALSE(parseStatusJson(withMember("stored_files", nlohmann::json::array({""}))).status.has_value());
    REQUIRE_FALSE(
        parseStatusJson(withMember("stored_files", nlohmann::json::array({std::string(256, 'a')}))).status.has_value());
}

TEST_CASE("StatusJson carries the storing state and the write failures of every channel") {
    collector_status status = makeStatus();
    status.channels[1].storing = false;
    status.channels[1].writeFailures = 42;

    const std::string text = toStatusJson(status);
    REQUIRE(text.find(R"({"id":1,"fps":30.0,"queue_length":2,"storing":false,"write_failures":42})") !=
            std::string::npos);

    const status_parse_result parsed = parseStatusJson(text);
    REQUIRE(parsed.status.has_value());
    REQUIRE(parsed.status->channels[0].storing);
    REQUIRE(parsed.status->channels[0].writeFailures == 0);
    REQUIRE_FALSE(parsed.status->channels[1].storing);
    REQUIRE(parsed.status->channels[1].writeFailures == 42);
}

TEST_CASE("StatusJson reads a channel entry without the storing fields as storing with no failure") {
    // a collector built before the fields existed sends only these three
    const nlohmann::json channel = {{"id", 0}, {"fps", 30.0}, {"queue_length", 0}};
    const status_parse_result parsed =
        parseStatusJson(withMember("channel_status", nlohmann::json::array({channel, channel, channel})));
    INFO(parsed.error);
    REQUIRE(parsed.status.has_value());
    REQUIRE(parsed.status->channels[2].storing);
    REQUIRE(parsed.status->channels[2].writeFailures == 0);
}

TEST_CASE("StatusJson refuses storing fields of the wrong type") {
    const nlohmann::json channel = {{"id", 0}, {"fps", 30.0}, {"queue_length", 0}};
    const auto refusedWith = [&channel](const char* key, const nlohmann::json& value) {
        nlohmann::json bad = channel;
        bad[key] = value;
        const status_parse_result parsed =
            parseStatusJson(withMember("channel_status", nlohmann::json::array({channel, channel, bad})));
        return !parsed.status.has_value() && parsed.error.find(key) != std::string::npos;
    };
    REQUIRE(refusedWith("storing", 1));
    REQUIRE(refusedWith("storing", "true"));
    REQUIRE(refusedWith("storing", nullptr));
    REQUIRE(refusedWith("write_failures", -1));
    REQUIRE(refusedWith("write_failures", 1.5));
    REQUIRE(refusedWith("write_failures", "3"));
}
