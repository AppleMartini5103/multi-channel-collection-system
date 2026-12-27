#include <cstdint>

#include <chrono>
#include <memory>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include <httplib.h>

#include "network/ServerUrl.h"
#include "source/NetworkStreamVideoSource.h"

// integration: the real source against an HTTP server on the loopback interface that hands out
// the sample files. HLS runs over HTTP, so this exercises the HLS path of the source. RTSP needs
// a stream server and is a field check

namespace {

constexpr const char* LOOPBACK = "127.0.0.1";
constexpr int SAMPLE_PICTURES = 60;  // 2 seconds at 30 fps
constexpr std::chrono::milliseconds TEST_RECONNECT_DELAY(200);
constexpr std::chrono::seconds WAIT_LIMIT(15);

// serves tests/data/video. can be stopped and started again on the same port
class FileServer {
public:
    FileServer() {
        start(0);
    }

    ~FileServer() {
        stop();
    }

    FileServer(const FileServer&) = delete;
    FileServer& operator=(const FileServer&) = delete;

    void stop() {
        if (_thread.joinable()) {
            _server->stop();
            _thread.join();
        }
    }

    void restart() {
        stop();
        start(_port);
    }

    std::string urlOf(const std::string& file) const {
        return std::string("http://") + LOOPBACK + ":" + std::to_string(_port) + "/" + file;
    }

private:
    void start(int port) {
        _server = std::make_unique<httplib::Server>();
        _server->set_mount_point("/", std::string(TEST_DATA_DIR) + "/video");
        if (port == 0) {
            _port = _server->bind_to_any_port(LOOPBACK);
        } else {
            _server->bind_to_port(LOOPBACK, port);
        }
        _thread = std::thread([this]() {
            _server->listen_after_bind();
        });
        _server->wait_until_ready();
    }

    std::unique_ptr<httplib::Server> _server;
    std::thread _thread;
    int _port = 0;
};

network_stream_config makeConfig(const std::string& url) {
    network_stream_config config;
    config.url = url;
    config.openTimeout = std::chrono::milliseconds(3000);
    config.readTimeout = std::chrono::milliseconds(2000);
    config.reconnectDelay = TEST_RECONNECT_DELAY;
    return config;
}

// reads until count pictures arrived, passing over the "retry" answers
int readPictures(NetworkStreamVideoSource& source, int count) {
    const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + WAIT_LIMIT;
    int pictures = 0;
    while (pictures < count && std::chrono::steady_clock::now() < deadline) {
        const video_read_result result = source.read();
        if (result.status == video_read_status::ok) {
            pictures += 1;
        } else if (result.status != video_read_status::retry) {
            break;
        }
    }
    return pictures;
}

}  // namespace

TEST_CASE("NetworkStreamVideoSource accepts only rtsp and http stream addresses") {
    REQUIRE(isValidStreamUrl("rtsp://192.168.0.10:554/stream1"));
    REQUIRE(isValidStreamUrl("http://camera.local/live/index.m3u8"));
    REQUIRE_FALSE(isValidStreamUrl(""));
    REQUIRE_FALSE(isValidStreamUrl("rtsp://"));
    REQUIRE_FALSE(isValidStreamUrl("https://camera.local/live/index.m3u8"));
    REQUIRE_FALSE(isValidStreamUrl("file:///etc/passwd"));
    REQUIRE_FALSE(isValidStreamUrl("video.mp4"));
    REQUIRE_FALSE(isValidStreamUrl("rtsp://host/stream one"));
    REQUIRE_FALSE(isValidStreamUrl("rtsp://host/" + std::string(1024, 'a')));

    NetworkStreamVideoSource source(makeConfig("ftp://host/stream"));
    REQUIRE_FALSE(source.open());
    REQUIRE(source.read().status == video_read_status::failed);
}

TEST_CASE("NetworkStreamVideoSource fails the first open of a stream that is not there") {
    int freedPort = 0;
    {
        httplib::Server probe;
        freedPort = probe.bind_to_any_port(LOOPBACK);
    }
    NetworkStreamVideoSource source(
        makeConfig(std::string("http://") + LOOPBACK + ":" + std::to_string(freedPort) + "/hls/sample.m3u8"));
    const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
    REQUIRE_FALSE(source.open());
    // bounded by the open timeout, not by the patience of the operating system
    REQUIRE(std::chrono::steady_clock::now() - before < std::chrono::seconds(8));
    REQUIRE_FALSE(source.get_info().has_value());
}

TEST_CASE("NetworkStreamVideoSource reads an HLS stream and connects again when it ends") {
    FileServer server;
    NetworkStreamVideoSource source(makeConfig(server.urlOf("hls/sample.m3u8")));
    REQUIRE(source.open());
    REQUIRE(source.get_info().has_value());
    REQUIRE(source.get_info()->width == 320);
    REQUIRE(source.get_info()->height == 240);

    // the sample is 60 pictures long. more than that can only come from a second connection
    REQUIRE(readPictures(source, SAMPLE_PICTURES + 10) == SAMPLE_PICTURES + 10);
    REQUIRE(source.get_lost_total() >= 1);
    REQUIRE(source.get_reconnect_total() >= 1);
}

TEST_CASE("NetworkStreamVideoSource reads a stream over plain HTTP too") {
    FileServer server;
    NetworkStreamVideoSource source(makeConfig(server.urlOf("sample_320x240_30fps_2s.mp4")));
    REQUIRE(source.open());
    REQUIRE(readPictures(source, 10) == 10);
}

TEST_CASE("NetworkStreamVideoSource keeps answering retry while the server is away and recovers") {
    FileServer server;
    NetworkStreamVideoSource source(makeConfig(server.urlOf("hls/sample.m3u8")));
    REQUIRE(source.open());
    REQUIRE(readPictures(source, 5) == 5);

    server.stop();
    // the pictures already received run out, then every read asks to be called again
    const std::chrono::steady_clock::time_point outage = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    int retries = 0;
    while (std::chrono::steady_clock::now() < outage) {
        const video_read_result result = source.read();
        REQUIRE(result.status != video_read_status::failed);
        REQUIRE(result.status != video_read_status::end_of_stream);
        if (result.status == video_read_status::retry) {
            retries += 1;
        }
    }
    REQUIRE(retries > 0);
    const uint64_t attemptsWhileAway = source.get_reconnect_total();
    // attempts are spaced by the reconnect delay and each takes as long as a refused connect
    // takes: a few in three seconds, not one per read
    REQUIRE(attemptsWhileAway >= 1);
    REQUIRE(attemptsWhileAway <= 20);

    server.restart();
    REQUIRE(readPictures(source, 5) == 5);
    // the size announced at the first open still holds
    REQUIRE(source.get_info()->width == 320);
}

TEST_CASE("NetworkStreamVideoSource is a live source") {
    NetworkStreamVideoSource source(makeConfig("rtsp://host/stream"));
    REQUIRE(source.isLive());
}
