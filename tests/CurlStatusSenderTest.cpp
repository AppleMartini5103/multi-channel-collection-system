#include <chrono>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include <httplib.h>
#include <nlohmann/json.hpp>

#include "network/CurlStatusSender.h"
#include "network/HttpStatusSender.h"
#include "server/StatusServer.h"
#include "util/time/TickWaiter.h"

// integration: the libcurl sender against the real server and against a server that misbehaves,
// over a real socket on the loopback interface

namespace {

constexpr const char* LOOPBACK = "127.0.0.1";
constexpr std::chrono::milliseconds TEST_TIMEOUT(3000);
constexpr std::chrono::milliseconds SHORT_TIMEOUT(300);
constexpr const char* VALID_STATUS =
    R"({"collector_id":"collector01","timestamp":"2026-12-06 06:00:00.000","state":"running","target_fps":30,)"
    R"("channel_status":[{"id":0,"fps":30.0,"queue_length":0},{"id":1,"fps":30.0,"queue_length":0},)"
    R"({"id":2,"fps":30.0,"queue_length":0}],"sync_status":{"max_offset_ms":0.4,"locked":true},)"
    R"("sensor_status":null,"stored_files":[],"rejected_sets":0,"dropped_frames":0,"dropped_packets":0})";

status_server_config makeServerConfig() {
    status_server_config config;
    config.bindAddress = LOOPBACK;
    config.port = 0;
    return config;
}

CurlStatusSender makeSender(int port, std::chrono::milliseconds timeout = TEST_TIMEOUT) {
    http_status_sender_config config;
    config.server.host = LOOPBACK;
    config.server.port = port;
    config.connectTimeout = timeout;
    config.readTimeout = timeout;
    return CurlStatusSender(config);
}

// an HTTP server whose POST /status does what a test tells it
class ScriptedServer {
public:
    explicit ScriptedServer(httplib::Server::Handler handler) {
        _server.Post("/status", std::move(handler));
        _port = _server.bind_to_any_port(LOOPBACK);
        _thread = std::thread([this]() {
            _server.listen_after_bind();
        });
        _server.wait_until_ready();
    }

    ~ScriptedServer() {
        _server.stop();
        _thread.join();
    }

    ScriptedServer(const ScriptedServer&) = delete;
    ScriptedServer& operator=(const ScriptedServer&) = delete;

    int get_port() const {
        return _port;
    }

private:
    httplib::Server _server;
    std::thread _thread;
    int _port = 0;
};

}  // namespace

TEST_CASE("CurlStatusSender delivers a status that GET /status hands out again", "[curl]") {
    StatusServer server(makeServerConfig(), nullptr);
    REQUIRE(server.start());
    CurlStatusSender sender = makeSender(server.get_port());

    const send_result first = sender.send(VALID_STATUS);
    INFO("error=" << first.error);
    REQUIRE(first.ok);
    REQUIRE(first.error.empty());
    // every send is a connection of its own: a second one works as the first
    REQUIRE(sender.send(VALID_STATUS).ok);

    httplib::Client client(LOOPBACK, server.get_port());
    const httplib::Result response = client.Get("/status");
    REQUIRE(response);
    REQUIRE(response->status == 200);
    const nlohmann::json document = nlohmann::json::parse(response->body);
    REQUIRE(document.at("collector_id") == "collector01");
    REQUIRE(document.at("timestamp") == "2026-12-06 06:00:00.000");
}

TEST_CASE("CurlStatusSender sends the body as it is, as JSON", "[curl]") {
    std::string receivedBody;
    std::string receivedType;
    ScriptedServer server([&](const httplib::Request& request, httplib::Response& response) {
        receivedBody = request.body;
        receivedType = request.get_header_value("Content-Type");
        response.status = 200;
    });
    // a body with a zero byte and no end marker of its own: the length is what counts
    const std::string body = std::string("{\"a\":\"") + std::string(1, '\0') + "b\"}";
    REQUIRE(makeSender(server.get_port()).send(body).ok);
    REQUIRE(receivedBody == body);
    REQUIRE(receivedType == "application/json");
}

TEST_CASE("CurlStatusSender reports the status code of a refusal", "[curl]") {
    StatusServer server(makeServerConfig(), nullptr);
    REQUIRE(server.start());
    CurlStatusSender sender = makeSender(server.get_port());

    const send_result refused = sender.send(R"({"collector_id":"collector01"})");
    REQUIRE_FALSE(refused.ok);
    REQUIRE(refused.error == "http status 400");
}

TEST_CASE("CurlStatusSender takes any answer but 200 for a failure", "[curl]") {
    for (const int status : {201, 204, 302, 404, 500, 503}) {
        ScriptedServer server([status](const httplib::Request&, httplib::Response& response) {
            response.status = status;
            // a redirect is not followed: the status goes to the server of the settings or nowhere
            response.set_header("Location", "http://127.0.0.1:1/status");
        });
        const send_result result = makeSender(server.get_port()).send(VALID_STATUS);
        REQUIRE_FALSE(result.ok);
        REQUIRE(result.error == "http status " + std::to_string(status));
    }
}

TEST_CASE("CurlStatusSender reports a server that is not there", "[curl]") {
    int freedPort = 0;
    {
        StatusServer server(makeServerConfig(), nullptr);
        REQUIRE(server.start());
        freedPort = server.get_port();
    }
    const send_result result = makeSender(freedPort).send(VALID_STATUS);
    REQUIRE_FALSE(result.ok);
    REQUIRE_FALSE(result.error.empty());
    REQUIRE(result.error != "not implemented");
}

TEST_CASE("CurlStatusSender gives up on a server that does not answer in time", "[curl]") {
    ScriptedServer server([](const httplib::Request&, httplib::Response& response) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        response.status = 200;
    });
    CurlStatusSender sender = makeSender(server.get_port(), SHORT_TIMEOUT);

    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    const send_result result = sender.send(VALID_STATUS);
    const std::chrono::milliseconds took =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    INFO("took_ms=" << took.count() << " error=" << result.error);
    REQUIRE_FALSE(result.ok);
    REQUIRE(result.error != "not implemented");
    // the limit is the connect timeout plus the read timeout; the answer would have taken 1500 ms
    REQUIRE(took >= SHORT_TIMEOUT);
    REQUIRE(took < std::chrono::milliseconds(1200));
}

TEST_CASE("CurlStatusSender does not keep an answer of any size", "[curl]") {
    ScriptedServer server([](const httplib::Request&, httplib::Response& response) {
        response.status = 200;
        response.set_content(std::string(static_cast<size_t>(4) * 1024 * 1024, 'x'), "text/plain");
    });
    const send_result result = makeSender(server.get_port()).send(VALID_STATUS);
    INFO("error=" << result.error);
    REQUIRE(result.ok);
}

// not a check: prints how long one send takes with each client. run with "[experiment]"
TEST_CASE("the two HTTP clients, time of one send", "[.][experiment][curl]") {
    constexpr int SENDS = 500;
    StatusServer server(makeServerConfig(), nullptr);
    REQUIRE(server.start());
    http_status_sender_config config;
    config.server.host = LOOPBACK;
    config.server.port = server.get_port();
    config.connectTimeout = TEST_TIMEOUT;
    config.readTimeout = TEST_TIMEOUT;
    HttpStatusSender httplibSender(config);
    CurlStatusSender curlSender(config);
    for (IStatusSender* sender :
         {static_cast<IStatusSender*>(&httplibSender), static_cast<IStatusSender*>(&curlSender),
          static_cast<IStatusSender*>(&httplibSender), static_cast<IStatusSender*>(&curlSender)}) {
        std::chrono::nanoseconds worst{0};
        const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
        for (int index = 0; index < SENDS; ++index) {
            const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
            const send_result result = sender->send(VALID_STATUS);
            const std::chrono::nanoseconds took = std::chrono::steady_clock::now() - before;
            INFO("send=" << index << " error=" << result.error);
            REQUIRE(result.ok);
            worst = took > worst ? took : worst;
        }
        const std::chrono::nanoseconds total = std::chrono::steady_clock::now() - started;
        std::cout << "[experiment] sender=" << sender->get_name() << " sends=" << SENDS
                  << " mean_us=" << std::chrono::duration_cast<std::chrono::microseconds>(total).count() / SENDS
                  << " worst_us=" << std::chrono::duration_cast<std::chrono::microseconds>(worst).count() << std::endl;
    }
}

// not a check: prints where the time of one cpp-httplib send goes. run with "[experiment][httplib]".
// a send on a new connection waits for the connect to finish, and that wait is what the timer of
// the system decides: the same sends are timed with the default timer and with the 1 ms timer that
// the capture stage holds while it runs
TEST_CASE("cpp-httplib client, time of one send by variant", "[.][experiment][httplib]") {
    constexpr int SENDS = 300;
    constexpr std::chrono::milliseconds SLOW(1);
    StatusServer server(makeServerConfig(), nullptr);
    REQUIRE(server.start());
    const std::string origin = std::string("http://") + LOOPBACK + ":" + std::to_string(server.get_port());
    struct variant {
        const char* name;
        bool reuse;
        bool post;
    };
    const variant variants[] = {
        {"post_new_connection", false, true},
        {"post_same_connection", true, true},
        {"get_new_connection", false, false},
        {"get_same_connection", true, false},
    };
    for (const bool fineTimer : {false, true, false, true}) {
        std::unique_ptr<TimerResolutionGuard> guard;
        if (fineTimer) {
            guard = std::make_unique<TimerResolutionGuard>();
        }
        for (const variant& item : variants) {
            httplib::Client shared(origin);
            shared.set_keep_alive(true);
            std::chrono::nanoseconds worst{0};
            int slow = 0;
            const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
            for (int index = 0; index < SENDS; ++index) {
                const std::chrono::steady_clock::time_point before = std::chrono::steady_clock::now();
                if (item.reuse) {
                    const httplib::Result answer =
                        item.post ? shared.Post("/status", VALID_STATUS, "application/json") : shared.Get("/status");
                    REQUIRE(answer);
                } else {
                    httplib::Client fresh(origin);
                    const httplib::Result answer =
                        item.post ? fresh.Post("/status", VALID_STATUS, "application/json") : fresh.Get("/status");
                    REQUIRE(answer);
                }
                const std::chrono::nanoseconds took = std::chrono::steady_clock::now() - before;
                worst = took > worst ? took : worst;
                slow += took > SLOW ? 1 : 0;
            }
            const std::chrono::nanoseconds total = std::chrono::steady_clock::now() - started;
            std::cout << "[experiment] timer=" << (fineTimer ? "1ms" : "default") << " variant=" << item.name
                      << " sends=" << SENDS
                      << " mean_us=" << std::chrono::duration_cast<std::chrono::microseconds>(total).count() / SENDS
                      << " over_1ms=" << slow
                      << " worst_us=" << std::chrono::duration_cast<std::chrono::microseconds>(worst).count()
                      << std::endl;
        }
    }
}
