#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include "network/HttpStatusSender.h"
#include "protocol/StatusJson.h"
#include "server/StatusServer.h"

// integration: the real sender, the real server and a real socket on the loopback interface

namespace {

constexpr const char* LOOPBACK = "127.0.0.1";
constexpr std::chrono::milliseconds TEST_TIMEOUT(3000);

class FakePublisher : public IControlPublisher {
public:
    bool publish(const std::string& payload) override {
        const std::lock_guard<std::mutex> lock(_mutex);
        if (!_available) {
            return false;
        }
        _published.push_back(payload);
        return true;
    }

    void set_available(bool available) {
        const std::lock_guard<std::mutex> lock(_mutex);
        _available = available;
    }

    std::vector<std::string> get_published() const {
        const std::lock_guard<std::mutex> lock(_mutex);
        return _published;
    }

private:
    mutable std::mutex _mutex;
    bool _available = true;               // guarded by _mutex
    std::vector<std::string> _published;  // guarded by _mutex
};

status_server_config makeServerConfig() {
    status_server_config config;
    config.bindAddress = LOOPBACK;
    config.port = 0;  // any free port: tests may run side by side
    return config;
}

HttpStatusSender makeSender(int port) {
    http_status_sender_config config;
    config.server.host = LOOPBACK;
    config.server.port = port;
    config.connectTimeout = TEST_TIMEOUT;
    config.readTimeout = TEST_TIMEOUT;
    return HttpStatusSender(config);
}

collector_status makeStatus(const std::string& timestamp) {
    collector_status status;
    status.collectorId = "collector01";
    status.timestamp = timestamp;
    status.state = collector_state::running;
    status.targetFps = 30;
    for (size_t id = 0; id < 3; ++id) {
        channel_report channel;
        channel.id = id;
        channel.fps = 30.0;
        channel.queueLength = 1;
        status.channels.push_back(channel);
    }
    status.maxOffsetMs = 0.86;
    status.locked = true;
    status.storedFiles = {"collector01_20261129_021005/ch0_20261129_021005.h264"};
    return status;
}

httplib::Client makeClient(int port) {
    httplib::Client client(LOOPBACK, port);
    client.set_connection_timeout(TEST_TIMEOUT);
    client.set_read_timeout(TEST_TIMEOUT);
    return client;
}

}  // namespace

TEST_CASE("StatusServer answers 404 before any status arrived") {
    StatusServer server(makeServerConfig(), nullptr);
    REQUIRE(server.start());
    httplib::Client client = makeClient(server.get_port());
    const httplib::Result response = client.Get("/status");
    REQUIRE(response);
    REQUIRE(response->status == 404);
    REQUIRE(nlohmann::json::parse(response->body).contains("error"));
}

TEST_CASE("HttpStatusSender delivers a status that GET /status hands out again") {
    StatusServer server(makeServerConfig(), nullptr);
    REQUIRE(server.start());
    HttpStatusSender sender = makeSender(server.get_port());

    REQUIRE(sender.send(toStatusJson(makeStatus("2026-11-29 02:10:05.123"))).ok);
    const send_result second = sender.send(toStatusJson(makeStatus("2026-11-29 02:10:25.123")));
    INFO("error=" << second.error);
    REQUIRE(second.ok);

    httplib::Client client = makeClient(server.get_port());
    const httplib::Result response = client.Get("/status");
    REQUIRE(response);
    REQUIRE(response->status == 200);
    const nlohmann::json document = nlohmann::json::parse(response->body);
    // the latest one, with the time the server received it
    REQUIRE(document.at("timestamp") == "2026-11-29 02:10:25.123");
    REQUIRE(document.at("received_at").get<std::string>().size() == 23);
    REQUIRE(document.at("collector_id") == "collector01");
    REQUIRE(document.at("channel_status").size() == 3);
    REQUIRE(document.at("sync_status").at("max_offset_ms") == 0.86);
    REQUIRE(document.at("sync_status").at("locked") == true);
    REQUIRE(document.at("sensor_status").is_null());
    REQUIRE(document.at("stored_files").size() == 1);
    REQUIRE(document.at("stored_files")[0] == "collector01_20261129_021005/ch0_20261129_021005.h264");
}

TEST_CASE("StatusServer refuses a status it cannot read and keeps the one it has") {
    StatusServer server(makeServerConfig(), nullptr);
    REQUIRE(server.start());
    HttpStatusSender sender = makeSender(server.get_port());
    REQUIRE(sender.send(toStatusJson(makeStatus("2026-11-29 02:10:05.123"))).ok);

    const send_result refused = sender.send(R"({"collector_id":"collector01"})");
    REQUIRE_FALSE(refused.ok);
    REQUIRE(refused.error == "http status 400");
    REQUIRE_FALSE(sender.send("not json").ok);

    httplib::Client client = makeClient(server.get_port());
    const httplib::Result response = client.Get("/status");
    REQUIRE(response);
    REQUIRE(nlohmann::json::parse(response->body).at("timestamp") == "2026-11-29 02:10:05.123");
}

TEST_CASE("StatusServer refuses a body over the size limit") {
    StatusServer server(makeServerConfig(), nullptr);
    REQUIRE(server.start());
    httplib::Client client = makeClient(server.get_port());
    const httplib::Result response = client.Post("/status", std::string(200 * 1024, 'x'), "application/json");
    // the library either answers 413 or closes the connection while the body is still coming
    if (response) {
        REQUIRE(response->status == 413);
    }
    const httplib::Result after = client.Get("/status");
    REQUIRE(after);
    REQUIRE(after->status == 404);
}

TEST_CASE("HttpStatusSender reports a server that is not there") {
    int freedPort = 0;
    {
        StatusServer server(makeServerConfig(), nullptr);
        REQUIRE(server.start());
        freedPort = server.get_port();
    }
    HttpStatusSender sender = makeSender(freedPort);
    const send_result result = sender.send(toStatusJson(makeStatus("2026-11-29 02:10:05.123")));
    REQUIRE_FALSE(result.ok);
    REQUIRE_FALSE(result.error.empty());
}

TEST_CASE("StatusServer publishes a valid command and refuses the others") {
    const std::shared_ptr<FakePublisher> publisher = std::make_shared<FakePublisher>();
    StatusServer server(makeServerConfig(), publisher);
    REQUIRE(server.start());
    httplib::Client client = makeClient(server.get_port());

    const httplib::Result start = client.Post("/control", R"({ "command" : "start" })", "application/json");
    REQUIRE(start);
    REQUIRE(start->status == 200);
    REQUIRE(nlohmann::json::parse(start->body).at("result") == "published");

    const httplib::Result channels =
        client.Post("/control", R"({"command":"set_channels","count":3})", "application/json");
    REQUIRE(channels);
    REQUIRE(channels->status == 200);

    const httplib::Result unknown = client.Post("/control", R"({"command":"reboot"})", "application/json");
    REQUIRE(unknown);
    REQUIRE(unknown->status == 400);
    const httplib::Result outOfRange =
        client.Post("/control", R"({"command":"set_channels","count":9})", "application/json");
    REQUIRE(outOfRange);
    REQUIRE(outOfRange->status == 400);

    // only the valid commands reached the publisher, in their canonical form
    const std::vector<std::string> published = publisher->get_published();
    REQUIRE(published.size() == 2);
    REQUIRE(published[0] == R"({"command":"start"})");
    REQUIRE(published[1] == R"({"command":"set_channels","count":3})");
}

TEST_CASE("StatusServer answers 503 when the command cannot be published") {
    const std::shared_ptr<FakePublisher> publisher = std::make_shared<FakePublisher>();
    publisher->set_available(false);
    StatusServer server(makeServerConfig(), publisher);
    REQUIRE(server.start());
    httplib::Client client = makeClient(server.get_port());
    const httplib::Result response = client.Post("/control", R"({"command":"stop"})", "application/json");
    REQUIRE(response);
    REQUIRE(response->status == 503);

    StatusServer withoutPublisher(makeServerConfig(), nullptr);
    REQUIRE(withoutPublisher.start());
    httplib::Client other = makeClient(withoutPublisher.get_port());
    const httplib::Result second = other.Post("/control", R"({"command":"stop"})", "application/json");
    REQUIRE(second);
    REQUIRE(second->status == 503);
}

TEST_CASE("StatusServer cannot be started twice and stops cleanly") {
    StatusServer server(makeServerConfig(), nullptr);
    REQUIRE(server.get_port() == 0);
    REQUIRE(server.start());
    REQUIRE(server.get_port() > 0);
    REQUIRE_FALSE(server.start());
    server.stop();
    server.stop();
}
