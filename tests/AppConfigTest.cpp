#include <string>

#include <catch2/catch_test_macros.hpp>

#include "config/AppConfig.h"

namespace {

// the smallest configuration that is accepted: three file channels, everything else by default
const char* const MINIMAL_CONFIG = R"({
  "capture": {
    "channels": [
      { "type": "file", "path": "ch0.mp4" },
      { "type": "file", "path": "ch1.mp4" },
      { "type": "file", "path": "ch2.mp4" }
    ]
  }
})";

std::string withCapture(const std::string& body) {
    return R"({ "capture": { "channels": [
      { "path": "a.mp4" }, { "path": "b.mp4" }, { "path": "c.mp4" } ], )" +
           body + " } }";
}

std::string withSection(const std::string& section) {
    return R"({ "capture": { "channels": [
      { "path": "a.mp4" }, { "path": "b.mp4" }, { "path": "c.mp4" } ] }, )" +
           section + " }";
}

}  // namespace

TEST_CASE("AppConfig keeps the defaults for every key that is absent") {
    const config_load_result result = parseAppConfig(MINIMAL_CONFIG);
    REQUIRE(result.config.has_value());
    const app_config& config = *result.config;

    REQUIRE(config.collectorId == "collector01");
    REQUIRE(config.fps == 30);
    REQUIRE(config.decoderThreads == 1);
    REQUIRE(config.channels.size() == 3);
    REQUIRE(config.channels[0].type == channel_source_type::file);
    REQUIRE(config.channels[0].path == "ch0.mp4");
    REQUIRE_FALSE(config.channels[0].loop);
    REQUIRE(config.encoderPreset == "veryfast");
    REQUIRE_FALSE(config.encoderZeroLatency);
    REQUIRE(config.segmentSeconds == 180);
    REQUIRE(config.cutMode == segment_cut_mode::force_keyframe);
    REQUIRE(config.diskUsageStopPercent == 90);
    REQUIRE(config.queueFrameSets == 8);
    REQUIRE(config.queuePackets == 64);
    REQUIRE(config.drainLimit.count() == 30000);
}

TEST_CASE("AppConfig reads every key of the full form") {
    const config_load_result result = parseAppConfig(R"({
      "collector_id": "rig-07_a",
      "capture": {
        "fps": 20,
        "decoder_threads": 4,
        "channels": [
          { "type": "file", "path": "ch0.mp4", "loop": true },
          { "type": "webcam", "path": "0" },
          { "type": "network", "path": "rtsp://host/stream" },
          { "type": "file", "path": "ch3.avi" }
        ]
      },
      "encoder": { "preset": "ultrafast", "zerolatency": true, "threads": 6 },
      "storage": { "output_dir": "data/out", "segment_seconds": 60, "cut_mode": "plain_cut" },
      "queue": { "frame_sets": 16, "packets": 128 },
      "shutdown": { "drain_limit_ms": 5000 }
    })");
    REQUIRE(result.config.has_value());
    const app_config& config = *result.config;

    REQUIRE(config.collectorId == "rig-07_a");
    REQUIRE(config.fps == 20);
    REQUIRE(config.decoderThreads == 4);
    REQUIRE(config.channels.size() == 4);
    REQUIRE(config.channels[0].loop);
    REQUIRE(config.channels[1].type == channel_source_type::webcam);
    REQUIRE(config.channels[2].type == channel_source_type::network);
    REQUIRE(config.channels[2].path == "rtsp://host/stream");
    REQUIRE(config.encoderPreset == "ultrafast");
    REQUIRE(config.encoderZeroLatency);
    REQUIRE(config.encoderThreads == 6);
    REQUIRE(config.outputDir == "data/out");
    REQUIRE(config.segmentSeconds == 60);
    REQUIRE(config.cutMode == segment_cut_mode::plain_cut);
    REQUIRE(config.queueFrameSets == 16);
    REQUIRE(config.queuePackets == 128);
    REQUIRE(config.drainLimit.count() == 5000);
}

TEST_CASE("AppConfig refuses text that is not a JSON object") {
    REQUIRE_FALSE(parseAppConfig("").config.has_value());
    REQUIRE_FALSE(parseAppConfig("{ not json").config.has_value());
    REQUIRE_FALSE(parseAppConfig("[1, 2, 3]").config.has_value());
    REQUIRE_FALSE(parseAppConfig("{}").config.has_value());
}

TEST_CASE("AppConfig refuses a channel count outside 3 to 4") {
    REQUIRE_FALSE(
        parseAppConfig(R"({ "capture": { "channels": [ { "path": "a" }, { "path": "b" } ] } })").config.has_value());
    REQUIRE_FALSE(parseAppConfig(R"({ "capture": { "channels": [
        { "path": "a" }, { "path": "b" }, { "path": "c" }, { "path": "d" }, { "path": "e" } ] } })")
                      .config.has_value());
    const config_load_result result = parseAppConfig(R"({ "capture": { "channels": "ch0.mp4" } })");
    REQUIRE_FALSE(result.config.has_value());
    REQUIRE_FALSE(result.error.empty());
}

TEST_CASE("AppConfig refuses a rate outside 20 to 30") {
    REQUIRE_FALSE(parseAppConfig(withCapture(R"("fps": 19)")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withCapture(R"("fps": 31)")).config.has_value());
    REQUIRE(parseAppConfig(withCapture(R"("fps": 20)")).config.has_value());
    REQUIRE(parseAppConfig(withCapture(R"("fps": 30)")).config.has_value());
}

TEST_CASE("AppConfig refuses a channel without a path or with an unknown type") {
    REQUIRE_FALSE(parseAppConfig(R"({ "capture": { "channels": [
        { "path": "a" }, { "path": "" }, { "path": "c" } ] } })")
                      .config.has_value());
    REQUIRE_FALSE(parseAppConfig(R"({ "capture": { "channels": [
        { "path": "a" }, { "type": "usb", "path": "b" }, { "path": "c" } ] } })")
                      .config.has_value());
}

TEST_CASE("AppConfig refuses a collector id that is not safe in a folder name") {
    REQUIRE_FALSE(parseAppConfig(withSection(R"("collector_id": "../escape")")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("collector_id": "")")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("collector_id": "a b")")).config.has_value());
    REQUIRE(parseAppConfig(withSection(R"("collector_id": "Rig_1-b")")).config.has_value());
}

TEST_CASE("AppConfig refuses values outside their range") {
    REQUIRE_FALSE(parseAppConfig(withCapture(R"("decoder_threads": 0)")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("encoder": { "threads": 65 })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("encoder": { "preset": "" })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("storage": { "segment_seconds": 0 })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("storage": { "cut_mode": "sometimes" })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("queue": { "frame_sets": 0 })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("queue": { "packets": -1 })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("shutdown": { "drain_limit_ms": -5 })")).config.has_value());
}

TEST_CASE("AppConfig refuses a value of the wrong type and says why") {
    const config_load_result result = parseAppConfig(withCapture(R"("fps": "thirty")"));
    REQUIRE_FALSE(result.config.has_value());
    REQUIRE(result.error.find("invalid configuration") != std::string::npos);
}

TEST_CASE("AppConfig fails to load a file that does not exist") {
    const config_load_result result = loadAppConfig("no_such_directory/no_such_config.json");
    REQUIRE_FALSE(result.config.has_value());
    REQUIRE_FALSE(result.error.empty());
}

TEST_CASE("AppConfig leaves the status report off unless a server is named") {
    const config_load_result result = parseAppConfig(MINIMAL_CONFIG);
    REQUIRE(result.config.has_value());
    REQUIRE(result.config->statusServerUrl.empty());
    REQUIRE(result.config->statusPeriod.count() == 20);
    REQUIRE(result.config->statusConnectTimeout.count() == 3000);
    REQUIRE(result.config->statusReadTimeout.count() == 3000);
    REQUIRE(result.config->statusRetryDelay.count() == 10);
}

TEST_CASE("AppConfig reads the status section") {
    const config_load_result result = parseAppConfig(withSection(R"("status": {
        "server_url": "http://10.0.0.5:9000", "period_s": 30,
        "connect_timeout_ms": 1500, "read_timeout_ms": 2500, "retry_delay_s": 5 })"));
    REQUIRE(result.config.has_value());
    REQUIRE(result.config->statusServerUrl == "http://10.0.0.5:9000");
    REQUIRE(result.config->statusPeriod.count() == 30);
    REQUIRE(result.config->statusConnectTimeout.count() == 1500);
    REQUIRE(result.config->statusReadTimeout.count() == 2500);
    REQUIRE(result.config->statusRetryDelay.count() == 5);
}

TEST_CASE("AppConfig refuses status values outside their range") {
    REQUIRE_FALSE(parseAppConfig(withSection(R"("status": { "server_url": "ftp://host" })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("status": { "server_url": "http://host/path" })")).config.has_value());
    // assignment 3.4: every 20 to 30 seconds
    REQUIRE_FALSE(parseAppConfig(withSection(R"("status": { "period_s": 19 })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("status": { "period_s": 31 })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("status": { "connect_timeout_ms": 0 })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("status": { "read_timeout_ms": 60001 })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("status": { "retry_delay_s": 0 })")).config.has_value());
    // the retry has to be over before the next period
    REQUIRE_FALSE(parseAppConfig(withSection(R"("status": { "retry_delay_s": 20 })")).config.has_value());
    REQUIRE(parseAppConfig(withSection(R"("status": { "retry_delay_s": 19 })")).config.has_value());
}

TEST_CASE("AppConfig leaves MQTT off unless a broker is named") {
    const config_load_result result = parseAppConfig(withSection(R"("collector_id": "rig-02")"));
    REQUIRE(result.config.has_value());
    REQUIRE(result.config->mqttBrokerUrl.empty());
    // the client id follows the collector id, the topics are the ones of the assignment
    REQUIRE(result.config->mqttClientId == "rig-02");
    REQUIRE(result.config->mqttStatusTopic == "video/status");
    REQUIRE(result.config->mqttControlTopic == "video/control");
}

TEST_CASE("AppConfig reads the mqtt section") {
    const config_load_result result = parseAppConfig(withSection(R"("mqtt": {
        "broker_url": "tcp://broker.local:2883", "client_id": "rig-7",
        "status_topic": "lab/video/status", "control_topic": "lab/video/control" })"));
    REQUIRE(result.config.has_value());
    REQUIRE(result.config->mqttBrokerUrl == "tcp://broker.local:2883");
    REQUIRE(result.config->mqttClientId == "rig-7");
    REQUIRE(result.config->mqttStatusTopic == "lab/video/status");
    REQUIRE(result.config->mqttControlTopic == "lab/video/control");
}

TEST_CASE("AppConfig refuses mqtt values it cannot use") {
    REQUIRE_FALSE(parseAppConfig(withSection(R"("mqtt": { "broker_url": "http://host:1883" })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("mqtt": { "broker_url": "tcp://host:0" })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("mqtt": { "client_id": "two words" })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("mqtt": { "status_topic": "" })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("mqtt": { "control_topic": "video/#" })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("mqtt": { "control_topic": "video/+/control" })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("mqtt": { "status_topic": "video/x", "control_topic": "video/x" })"))
                      .config.has_value());
}

TEST_CASE("AppConfig simulates the sensors over the decided ranges unless told otherwise") {
    const config_load_result result = parseAppConfig(MINIMAL_CONFIG);
    REQUIRE(result.config.has_value());
    REQUIRE(result.config->sensorType == sensor_source_type::simulated);
    REQUIRE(result.config->sensorPeriod.count() == 100);
    REQUIRE(result.config->sensorSeed == 1);
    REQUIRE(result.config->sensorTemperature.minimum == -40.0);
    REQUIRE(result.config->sensorTemperature.maximum == 85.0);
    REQUIRE(result.config->sensorHumidity.maximum == 100.0);
    REQUIRE(result.config->sensorAcceleration.minimum == -19.6);
}

TEST_CASE("AppConfig reads the sensor section") {
    const config_load_result csv = parseAppConfig(
        withSection(R"("sensor": { "type": "csv", "path": "data/sensor.csv", "loop": false, "period_ms": 250 })"));
    REQUIRE(csv.config.has_value());
    REQUIRE(csv.config->sensorType == sensor_source_type::csv);
    REQUIRE(csv.config->sensorPath == "data/sensor.csv");
    REQUIRE_FALSE(csv.config->sensorLoop);
    REQUIRE(csv.config->sensorPeriod.count() == 250);

    const config_load_result simulated = parseAppConfig(withSection(R"("sensor": { "seed": 77,
        "temperature": { "min": 10, "max": 30 }, "humidity": { "max": 60 }, "acceleration": { "min": 0 } })"));
    REQUIRE(simulated.config.has_value());
    REQUIRE(simulated.config->sensorSeed == 77);
    REQUIRE(simulated.config->sensorTemperature.minimum == 10.0);
    REQUIRE(simulated.config->sensorTemperature.maximum == 30.0);
    // a key that is absent keeps its default
    REQUIRE(simulated.config->sensorHumidity.minimum == 0.0);
    REQUIRE(simulated.config->sensorHumidity.maximum == 60.0);
    REQUIRE(simulated.config->sensorAcceleration.minimum == 0.0);
    REQUIRE(simulated.config->sensorAcceleration.maximum == 19.6);
}

TEST_CASE("AppConfig refuses sensor values it cannot use") {
    REQUIRE_FALSE(parseAppConfig(withSection(R"("sensor": { "type": "i2c" })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("sensor": { "type": "csv" })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("sensor": { "period_ms": 9 })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("sensor": { "period_ms": 60001 })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("sensor": { "seed": -1 })")).config.has_value());
    REQUIRE_FALSE(
        parseAppConfig(withSection(R"("sensor": { "temperature": { "min": 5, "max": 1 } })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("sensor": { "humidity": [0, 100] })")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withSection(R"("sensor": { "acceleration": { "max": 1e9 } })")).config.has_value());
}

TEST_CASE("AppConfig takes a device index as the path of a webcam channel") {
    REQUIRE(parseWebcamIndex("0") == 0);
    REQUIRE(parseWebcamIndex("63") == 63);
    REQUIRE_FALSE(parseWebcamIndex("").has_value());
    REQUIRE_FALSE(parseWebcamIndex("64").has_value());
    REQUIRE_FALSE(parseWebcamIndex("-1").has_value());
    REQUIRE_FALSE(parseWebcamIndex("1x").has_value());
    REQUIRE_FALSE(parseWebcamIndex("camera").has_value());

    REQUIRE_FALSE(parseAppConfig(R"({ "capture": { "channels": [
        { "path": "a.mp4" }, { "type": "webcam", "path": "front" }, { "path": "c.mp4" } ] } })")
                      .config.has_value());
    REQUIRE(parseAppConfig(R"({ "capture": { "channels": [
        { "path": "a.mp4" }, { "type": "webcam", "path": "1" }, { "path": "c.mp4" } ] } })")
                .config.has_value());
}

TEST_CASE("AppConfig bounds the time a tick release waits for a late channel") {
    REQUIRE(parseAppConfig(MINIMAL_CONFIG).config->releaseWaitLimit.count() == 8);
    REQUIRE(parseAppConfig(withCapture(R"("release_wait_ms": 0)")).config->releaseWaitLimit.count() == 0);
    REQUIRE(parseAppConfig(withCapture(R"("release_wait_ms": 16)")).config->releaseWaitLimit.count() == 16);
    REQUIRE_FALSE(parseAppConfig(withCapture(R"("release_wait_ms": -1)")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withCapture(R"("release_wait_ms": 17)")).config.has_value());
}

TEST_CASE("the read ahead of a file channel is a setting between 0 and 8", "[config]") {
    REQUIRE(parseAppConfig(MINIMAL_CONFIG).config->readAheadFrames == 4);
    REQUIRE(parseAppConfig(withCapture(R"("read_ahead_frames": 0)")).config->readAheadFrames == 0);
    REQUIRE(parseAppConfig(withCapture(R"("read_ahead_frames": 8)")).config->readAheadFrames == 8);
    REQUIRE_FALSE(parseAppConfig(withCapture(R"("read_ahead_frames": -1)")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withCapture(R"("read_ahead_frames": 9)")).config.has_value());
}

TEST_CASE("AppConfig asks for the CA file as soon as an address is encrypted") {
    REQUIRE(parseAppConfig(MINIMAL_CONFIG).config->tlsCaFile.empty());

    REQUIRE_FALSE(
        parseAppConfig(withSection(R"("status": { "server_url": "https://127.0.0.1:8080" })")).config.has_value());
    REQUIRE_FALSE(
        parseAppConfig(withSection(R"("mqtt": { "broker_url": "ssl://127.0.0.1:8883" })")).config.has_value());

    const config_load_result result = parseAppConfig(withSection(
        R"("status": { "server_url": "https://127.0.0.1:8080" }, "mqtt": { "broker_url": "ssl://127.0.0.1:8883" },
           "tls": { "ca_file": "certs/ca.crt" })"));
    REQUIRE(result.config.has_value());
    REQUIRE(result.config->tlsCaFile == "certs/ca.crt");
    // a CA file without an encrypted address is allowed: it is simply not used
    REQUIRE(parseAppConfig(withSection(R"("tls": { "ca_file": "certs/ca.crt" })")).config.has_value());
}

TEST_CASE("the jitter buffer of a live channel is a setting between 0 and 8", "[config]") {
    REQUIRE(parseAppConfig(MINIMAL_CONFIG).config->jitterBufferFrames == 3);
    REQUIRE(parseAppConfig(withCapture(R"("jitter_buffer_frames": 0)")).config->jitterBufferFrames == 0);
    REQUIRE(parseAppConfig(withCapture(R"("jitter_buffer_frames": 8)")).config->jitterBufferFrames == 8);
    REQUIRE_FALSE(parseAppConfig(withCapture(R"("jitter_buffer_frames": -1)")).config.has_value());
    REQUIRE_FALSE(parseAppConfig(withCapture(R"("jitter_buffer_frames": 9)")).config.has_value());
}

TEST_CASE("AppConfig chooses the HTTP client of the status by name", "[config]") {
    // without the key: the default (user decision 2026-12-24)
    const config_load_result plain = parseAppConfig(withSection(R"("status": { "period_s": 20 })"));
    REQUIRE(plain.config.has_value());
    REQUIRE(plain.config->statusHttpClient == http_client_kind::curl);

    const config_load_result named = parseAppConfig(withSection(R"("status": { "http_client": "httplib" })"));
    REQUIRE(named.config.has_value());
    REQUIRE(named.config->statusHttpClient == http_client_kind::httplib);

    const config_load_result curl = parseAppConfig(withSection(R"("status": { "http_client": "curl" })"));
    REQUIRE(curl.config.has_value());
    REQUIRE(curl.config->statusHttpClient == http_client_kind::curl);

    for (const char* text : {R"("status": { "http_client": "" })", R"("status": { "http_client": "CURL" })",
                             R"("status": { "http_client": "wininet" })", R"("status": { "http_client": 1 })"}) {
        const config_load_result refused = parseAppConfig(withSection(text));
        REQUIRE_FALSE(refused.config.has_value());
        REQUIRE_FALSE(refused.error.empty());
    }
}

TEST_CASE("AppConfig chooses the library of a webcam channel by name", "[config]") {
    const auto withChannels = [](const std::string& webcam) {
        return withSection(R"("capture": { "channels": [ { "path": "a.mp4" }, )" + webcam +
                           R"(, { "path": "c.mp4" } ] })");
    };
    const config_load_result plain = parseAppConfig(withChannels(R"({ "type": "webcam", "path": "0" })"));
    REQUIRE(plain.config.has_value());
    REQUIRE(plain.config->channels[1].backend == camera_backend::opencv);

    const config_load_result opencv =
        parseAppConfig(withChannels(R"({ "type": "webcam", "path": "0", "backend": "opencv" })"));
    REQUIRE(opencv.config.has_value());
    REQUIRE(opencv.config->channels[1].backend == camera_backend::opencv);

    const config_load_result ccap =
        parseAppConfig(withChannels(R"({ "type": "webcam", "path": "0", "backend": "ccap" })"));
    REQUIRE(ccap.config.has_value());
    REQUIRE(ccap.config->channels[1].backend == camera_backend::ccap);

    // an unknown name, a wrong type, and a backend on a channel that is not a camera
    for (const char* webcam :
         {R"({ "type": "webcam", "path": "0", "backend": "dshow" })",
          R"({ "type": "webcam", "path": "0", "backend": "" })", R"({ "type": "webcam", "path": "0", "backend": 2 })",
          R"({ "type": "file", "path": "b.mp4", "backend": "ccap" })",
          R"({ "type": "network", "path": "rtsp://127.0.0.1/a", "backend": "opencv" })"}) {
        const config_load_result refused = parseAppConfig(withChannels(webcam));
        REQUIRE_FALSE(refused.config.has_value());
        REQUIRE_FALSE(refused.error.empty());
    }
}

TEST_CASE("AppConfig chooses the encoder by name", "[config]") {
    const config_load_result plain = parseAppConfig(withSection(R"("encoder": { "preset": "veryfast" })"));
    REQUIRE(plain.config.has_value());
    REQUIRE(plain.config->encoderBackend == encoder_backend::x264);

    const config_load_result x264 = parseAppConfig(withSection(R"("encoder": { "backend": "x264" })"));
    REQUIRE(x264.config.has_value());
    REQUIRE(x264.config->encoderBackend == encoder_backend::x264);

    const config_load_result ffmpeg = parseAppConfig(withSection(R"("encoder": { "backend": "ffmpeg" })"));
    REQUIRE(ffmpeg.config.has_value());
    REQUIRE(ffmpeg.config->encoderBackend == encoder_backend::ffmpeg);

    for (const char* text : {R"("encoder": { "backend": "" })", R"("encoder": { "backend": "FFMPEG" })",
                             R"("encoder": { "backend": "nvenc" })", R"("encoder": { "backend": 0 })"}) {
        const config_load_result refused = parseAppConfig(withSection(text));
        REQUIRE_FALSE(refused.config.has_value());
        REQUIRE_FALSE(refused.error.empty());
    }
}

TEST_CASE("AppConfig chooses the stage queue by name", "[config]") {
    // without the key: the queue the assignment asks for (user decision 2026-12-27)
    const config_load_result plain = parseAppConfig(withSection(R"("queue": { "packets": 64 })"));
    REQUIRE(plain.config.has_value());
    REQUIRE(plain.config->queueBackend == queue_backend::mutex);

    const config_load_result named = parseAppConfig(withSection(R"("queue": { "backend": "mutex" })"));
    REQUIRE(named.config.has_value());
    REQUIRE(named.config->queueBackend == queue_backend::mutex);

    const config_load_result lockFree = parseAppConfig(withSection(R"("queue": { "backend": "lock_free" })"));
    REQUIRE(lockFree.config.has_value());
    REQUIRE(lockFree.config->queueBackend == queue_backend::lock_free);
    // the other keys of the section keep their defaults
    REQUIRE(lockFree.config->queueFrameSets == 8);
    REQUIRE(lockFree.config->queuePackets == 64);

    for (const char* text :
         {R"("queue": { "backend": "" })", R"("queue": { "backend": "LOCK_FREE" })",
          R"("queue": { "backend": "lock-free" })", R"("queue": { "backend": "wait_free" })",
          R"("queue": { "backend": 1 })", R"("queue": { "backend": null })", R"("queue": { "backend": ["mutex"] })"}) {
        const config_load_result refused = parseAppConfig(withSection(text));
        REQUIRE_FALSE(refused.config.has_value());
        REQUIRE(refused.error.find("queue.backend") != std::string::npos);
    }
}

TEST_CASE("AppConfig chooses how the capture threads wait for a tick by name", "[config]") {
    // without the key: the way used so far (user decision 2026-12-27)
    const config_load_result plain = parseAppConfig(withCapture(R"("release_wait_ms": 8)"));
    REQUIRE(plain.config.has_value());
    REQUIRE(plain.config->tickWait == tick_wait::spin);

    const config_load_result spin = parseAppConfig(withCapture(R"("tick_wait": "spin")"));
    REQUIRE(spin.config.has_value());
    REQUIRE(spin.config->tickWait == tick_wait::spin);

    const config_load_result sleep = parseAppConfig(withCapture(R"("tick_wait": "sleep")"));
    REQUIRE(sleep.config.has_value());
    REQUIRE(sleep.config->tickWait == tick_wait::sleep);
    // the other keys of the section keep their defaults
    REQUIRE(sleep.config->releaseWaitLimit.count() == 8);

    for (const char* text :
         {R"("tick_wait": "")", R"("tick_wait": "SPIN")", R"("tick_wait": "yield")", R"("tick_wait": "block")",
          R"("tick_wait": 0)", R"("tick_wait": null)", R"("tick_wait": true)", R"("tick_wait": ["spin"])"}) {
        const config_load_result refused = parseAppConfig(withCapture(text));
        REQUIRE_FALSE(refused.config.has_value());
        REQUIRE(refused.error.find("capture.tick_wait") != std::string::npos);
    }
}

TEST_CASE("AppConfig chooses what happens to a rejected set by name", "[config]") {
    // without the section: the set is dropped, as the assignment asks (user decision 2026-12-27)
    const config_load_result plain = parseAppConfig(withSection(R"("queue": { "packets": 64 })"));
    REQUIRE(plain.config.has_value());
    REQUIRE(plain.config->rejectedSet == rejected_set::drop);

    const config_load_result empty = parseAppConfig(withSection(R"("sync": {})"));
    REQUIRE(empty.config.has_value());
    REQUIRE(empty.config->rejectedSet == rejected_set::drop);

    const config_load_result drop = parseAppConfig(withSection(R"("sync": { "rejected_set": "drop" })"));
    REQUIRE(drop.config.has_value());
    REQUIRE(drop.config->rejectedSet == rejected_set::drop);

    const config_load_result store = parseAppConfig(withSection(R"("sync": { "rejected_set": "store" })"));
    REQUIRE(store.config.has_value());
    REQUIRE(store.config->rejectedSet == rejected_set::store);

    for (const char* text : {R"("sync": { "rejected_set": "" })", R"("sync": { "rejected_set": "STORE" })",
                             R"("sync": { "rejected_set": "keep" })", R"("sync": { "rejected_set": 1 })",
                             R"("sync": { "rejected_set": null })", R"("sync": { "rejected_set": true })",
                             R"("sync": { "rejected_set": ["store"] })"}) {
        const config_load_result refused = parseAppConfig(withSection(text));
        REQUIRE_FALSE(refused.config.has_value());
        REQUIRE(refused.error.find("sync.rejected_set") != std::string::npos);
    }

    // the section knows this one key
    const config_load_result unknown = parseAppConfig(withSection(R"("sync": { "tolerance_ms": 2 })"));
    REQUIRE_FALSE(unknown.config.has_value());
    REQUIRE(unknown.error.find("sync.tolerance_ms") != std::string::npos);
}

TEST_CASE("AppConfig refuses a key it does not know and names it") {
    SECTION("a section that does not exist") {
        const config_load_result refused = parseAppConfig(withSection(R"("storege": { "output_dir": "out" })"));
        REQUIRE_FALSE(refused.config.has_value());
        REQUIRE(refused.error.find("unknown key storege") != std::string::npos);
    }
    SECTION("a misspelt key of the capture section") {
        const config_load_result refused = parseAppConfig(withCapture(R"("decoder_thread": 4)"));
        REQUIRE_FALSE(refused.config.has_value());
        REQUIRE(refused.error.find("unknown key capture.decoder_thread") != std::string::npos);
    }
    SECTION("a misspelt key of every other section") {
        const char* const cases[][2] = {
            {R"("encoder": { "presets": "fast" })", "unknown key encoder.presets"},
            {R"("storage": { "segment_second": 60 })", "unknown key storage.segment_second"},
            {R"("queue": { "frame_set": 4 })", "unknown key queue.frame_set"},
            {R"("shutdown": { "drain_limit": 100 })", "unknown key shutdown.drain_limit"},
            {R"("status": { "period": 5 })", "unknown key status.period"},
            {R"("mqtt": { "broker": "tcp://localhost:1883" })", "unknown key mqtt.broker"},
            {R"("tls": { "ca": "ca.pem" })", "unknown key tls.ca"},
            {R"("sensor": { "period": 100 })", "unknown key sensor.period"},
        };
        for (const auto& entry : cases) {
            const config_load_result refused = parseAppConfig(withSection(entry[0]));
            REQUIRE_FALSE(refused.config.has_value());
            REQUIRE(refused.error.find(entry[1]) != std::string::npos);
        }
    }
    SECTION("a misspelt key of a channel") {
        const config_load_result refused = parseAppConfig(R"({ "capture": { "channels": [
          { "path": "a.mp4" }, { "path": "b.mp4", "looop": true }, { "path": "c.mp4" } ] } })");
        REQUIRE_FALSE(refused.config.has_value());
        REQUIRE(refused.error.find("unknown key capture.channels[].looop") != std::string::npos);
    }
    SECTION("a misspelt key of a sensor range") {
        const config_load_result refused =
            parseAppConfig(withSection(R"("sensor": { "temperature": { "min": 1.0, "maximum": 2.0 } })"));
        REQUIRE_FALSE(refused.config.has_value());
        REQUIRE(refused.error.find("unknown key sensor.temperature.maximum") != std::string::npos);
    }
    SECTION("a key that differs only in case is unknown too") {
        const config_load_result refused = parseAppConfig(withCapture(R"("FPS": 30)"));
        REQUIRE_FALSE(refused.config.has_value());
        REQUIRE(refused.error.find("unknown key capture.FPS") != std::string::npos);
    }
}

TEST_CASE("AppConfig accepts a document that names every key it knows") {
    const config_load_result result = parseAppConfig(R"({
      "collector_id": "c1",
      "capture": { "fps": 30, "decoder_threads": 1, "release_wait_ms": 8, "read_ahead_frames": 4,
        "jitter_buffer_frames": 3, "channels": [
          { "type": "file", "path": "a.mp4", "loop": true },
          { "type": "webcam", "path": "0", "backend": "opencv" },
          { "type": "network", "path": "rtsp://host/stream" } ] },
      "encoder": { "backend": "x264", "preset": "veryfast", "zerolatency": false, "threads": 0 },
      "storage": { "output_dir": "output", "segment_seconds": 180, "cut_mode": "force_keyframe" },
      "queue": { "backend": "mutex", "frame_sets": 8, "packets": 64 },
      "shutdown": { "drain_limit_ms": 2000 },
      "status": { "server_url": "http://localhost:8080", "http_client": "curl", "period_s": 20,
        "connect_timeout_ms": 1000, "read_timeout_ms": 3000, "retry_delay_s": 10 },
      "mqtt": { "broker_url": "tcp://localhost:1883", "client_id": "c1", "status_topic": "a/b",
        "control_topic": "a/c" },
      "tls": { "ca_file": "" },
      "sensor": { "type": "simulated", "path": "", "loop": true, "period_ms": 100, "seed": 1,
        "temperature": { "min": 20.0, "max": 30.0 }, "humidity": { "min": 30.0, "max": 60.0 },
        "acceleration": { "min": 0.0, "max": 2.0 } }
    })");
    INFO(result.error);
    REQUIRE(result.config.has_value());
}

TEST_CASE("AppConfig reads the disk usage limit and refuses one outside 0 to 100") {
    const auto read = [](const std::string& value) {
        return parseAppConfig(withSection(R"("storage": { "disk_usage_stop_percent": )" + value + " }"));
    };
    REQUIRE(read("75").config.has_value());
    CHECK(read("75").config->diskUsageStopPercent == 75);
    // 0 turns the limit off, 100 stops only at a full disk
    REQUIRE(read("0").config.has_value());
    CHECK(read("0").config->diskUsageStopPercent == 0);
    REQUIRE(read("100").config.has_value());
    CHECK(read("100").config->diskUsageStopPercent == 100);

    CHECK_FALSE(read("-1").config.has_value());
    CHECK_FALSE(read("101").config.has_value());
    CHECK_FALSE(read("4000000000").config.has_value());
    CHECK_FALSE(read("89.5").config.has_value());
    CHECK_FALSE(read(R"("90")").config.has_value());
    CHECK_FALSE(read("true").config.has_value());
}
