#include <cstddef>
#include <cstdio>

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <httplib.h>

#include "server/StatusServer.h"

// how the server behaves when its threads are busy. the tests in the first half always run,
// with short waits. the experiment at the end is hidden: it takes minutes and prints a table
//   collector_tests "[experiment]"

namespace {

using test_clock_t = std::chrono::steady_clock;

constexpr const char* LOOPBACK = "127.0.0.1";
constexpr std::chrono::seconds NO_KEEP_ALIVE(0);
constexpr std::chrono::seconds DEFAULT_KEEP_ALIVE(5);
constexpr const char* JSON_TYPE = "application/json";
constexpr const char* STOP_COMMAND = R"({"command":"stop"})";
constexpr const char* VALID_STATUS =
    R"({"collector_id":"collector01","timestamp":"2026-11-29 02:10:05.123","state":"running","target_fps":30,)"
    R"("channel_status":[{"id":0,"fps":30.0,"queue_length":0},{"id":1,"fps":30.0,"queue_length":0},)"
    R"({"id":2,"fps":30.0,"queue_length":0}],"sync_status":{"max_offset_ms":0.4,"locked":true},)"
    R"("sensor_status":null,"stored_files":[],"rejected_sets":0,"dropped_frames":0,"dropped_packets":0})";

// a broker that takes its time: publish() blocks for the given time, then succeeds
class SlowPublisher : public IControlPublisher {
public:
    explicit SlowPublisher(std::chrono::milliseconds delay)
        : _delay(delay)
        , _inFlight(0) {
    }

    bool publish(const std::string& /*payload*/) override {
        _inFlight.fetch_add(1);
        std::this_thread::sleep_for(_delay);
        _inFlight.fetch_sub(1);
        return true;
    }

    int get_inFlight() const {
        return _inFlight.load();
    }

private:
    std::chrono::milliseconds _delay;
    std::atomic<int> _inFlight;
};

struct request_outcome {
    bool answered = false;  // a response came back
    int status = 0;
    std::chrono::milliseconds elapsed{0};
};

request_outcome post(int port, const char* path, const char* body, std::chrono::milliseconds timeout) {
    httplib::Client client(LOOPBACK, port);
    client.set_connection_timeout(timeout);
    client.set_read_timeout(timeout);
    const test_clock_t::time_point before = test_clock_t::now();
    const httplib::Result response = client.Post(path, body, JSON_TYPE);
    request_outcome outcome;
    outcome.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(test_clock_t::now() - before);
    outcome.answered = static_cast<bool>(response);
    outcome.status = response ? response->status : 0;
    return outcome;
}

status_server_config makeConfig(size_t workers, size_t waiting, std::chrono::seconds keepAliveTimeout) {
    status_server_config config;
    config.bindAddress = LOOPBACK;
    config.port = 0;
    config.workerThreads = workers;
    config.maxWaitingConnections = waiting;
    config.keepAliveTimeout = keepAliveTimeout;
    return config;
}

// starts count commands that each hold a worker thread, and waits until the server is inside them all
std::vector<std::thread> holdWorkers(int port, const SlowPublisher& publisher, int count,
                                     std::chrono::milliseconds timeout) {
    std::vector<std::thread> holders;
    for (int index = 0; index < count; ++index) {
        holders.emplace_back([port, timeout]() {
            post(port, "/control", STOP_COMMAND, timeout);
        });
    }
    const test_clock_t::time_point deadline = test_clock_t::now() + std::chrono::seconds(5);
    while (publisher.get_inFlight() < count && test_clock_t::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return holders;
}

void joinAll(std::vector<std::thread>& threads) {
    for (std::thread& thread : threads) {
        thread.join();
    }
}

}  // namespace

TEST_CASE("StatusServer takes a status while commands wait for the broker") {
    constexpr std::chrono::milliseconds BROKER_DELAY(600);
    constexpr std::chrono::milliseconds CLIENT_TIMEOUT(3000);
    const std::shared_ptr<SlowPublisher> publisher = std::make_shared<SlowPublisher>(BROKER_DELAY);
    StatusServer server(makeConfig(4, 4, NO_KEEP_ALIVE), publisher);
    REQUIRE(server.start());

    // three of the four threads are inside a command
    std::vector<std::thread> holders = holdWorkers(server.get_port(), *publisher, 3, CLIENT_TIMEOUT);
    REQUIRE(publisher->get_inFlight() == 3);
    const request_outcome status = post(server.get_port(), "/status", VALID_STATUS, CLIENT_TIMEOUT);
    joinAll(holders);

    REQUIRE(status.answered);
    REQUIRE(status.status == 200);
    // served by the free thread, not after the commands
    REQUIRE(status.elapsed < BROKER_DELAY / 2);
}

TEST_CASE("StatusServer lets a connection wait when every thread is busy and serves it afterwards") {
    constexpr std::chrono::milliseconds BROKER_DELAY(500);
    constexpr std::chrono::milliseconds CLIENT_TIMEOUT(3000);
    const std::shared_ptr<SlowPublisher> publisher = std::make_shared<SlowPublisher>(BROKER_DELAY);
    StatusServer server(makeConfig(2, 2, NO_KEEP_ALIVE), publisher);
    REQUIRE(server.start());

    std::vector<std::thread> holders = holdWorkers(server.get_port(), *publisher, 2, CLIENT_TIMEOUT);
    REQUIRE(publisher->get_inFlight() == 2);
    const request_outcome status = post(server.get_port(), "/status", VALID_STATUS, CLIENT_TIMEOUT);
    joinAll(holders);

    // it had to wait for a thread, and was served once one came free
    REQUIRE(status.answered);
    REQUIRE(status.status == 200);
    REQUIRE(status.elapsed >= BROKER_DELAY / 4);
}

TEST_CASE("StatusServer closes a connection at once when threads and waiting places are taken") {
    constexpr std::chrono::milliseconds BROKER_DELAY(1200);
    constexpr std::chrono::milliseconds CLIENT_TIMEOUT(5000);
    const std::shared_ptr<SlowPublisher> publisher = std::make_shared<SlowPublisher>(BROKER_DELAY);
    StatusServer server(makeConfig(1, 1, NO_KEEP_ALIVE), publisher);
    REQUIRE(server.start());
    const int port = server.get_port();

    std::vector<std::thread> holders = holdWorkers(port, *publisher, 1, CLIENT_TIMEOUT);
    REQUIRE(publisher->get_inFlight() == 1);
    // takes the one waiting place
    request_outcome waiting;
    const std::chrono::milliseconds waitTimeout = CLIENT_TIMEOUT;
    std::thread waiter([port, &waiting, waitTimeout]() {
        waiting = post(port, "/status", VALID_STATUS, waitTimeout);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    // nothing is left for this one: it is turned away long before the command is done
    const request_outcome refused = post(port, "/status", VALID_STATUS, CLIENT_TIMEOUT);
    REQUIRE_FALSE(refused.answered);
    REQUIRE(refused.elapsed < BROKER_DELAY / 2);

    waiter.join();
    joinAll(holders);
    REQUIRE(waiting.answered);
    REQUIRE(waiting.status == 200);
}

namespace {

// a client that made one request and keeps its connection open without using it
std::unique_ptr<httplib::Client> makeIdleClient(int port) {
    std::unique_ptr<httplib::Client> client = std::make_unique<httplib::Client>(LOOPBACK, port);
    client->set_keep_alive(true);
    client->set_connection_timeout(std::chrono::seconds(3));
    client->set_read_timeout(std::chrono::seconds(10));
    const httplib::Result response = client->Post("/status", VALID_STATUS, JSON_TYPE);
    if (!response || response->status != 200) {
        return nullptr;
    }
    return client;
}

}  // namespace

TEST_CASE("StatusServer keeps a thread with an idle keep-alive client until the keep-alive time is over") {
    constexpr std::chrono::milliseconds CLIENT_TIMEOUT(4000);
    constexpr std::chrono::seconds KEEP_ALIVE(1);
    StatusServer server(makeConfig(1, 1, KEEP_ALIVE), nullptr);
    REQUIRE(server.start());

    const std::unique_ptr<httplib::Client> idle = makeIdleClient(server.get_port());
    REQUIRE(idle != nullptr);
    // the only thread stays with the idle client: this request waits until the keep-alive time is over
    const request_outcome status = post(server.get_port(), "/status", VALID_STATUS, CLIENT_TIMEOUT);
    INFO("elapsed_ms=" << status.elapsed.count());
    REQUIRE(status.answered);
    REQUIRE(status.status == 200);
    REQUIRE(status.elapsed >= std::chrono::milliseconds(500));
    REQUIRE(status.elapsed < CLIENT_TIMEOUT);
}

TEST_CASE("StatusServer serves at once past an idle client when a thread is left or keep-alive is off") {
    constexpr std::chrono::milliseconds CLIENT_TIMEOUT(4000);
    // two threads: one stays with the idle client, the other serves
    {
        StatusServer server(makeConfig(2, 1, DEFAULT_KEEP_ALIVE), nullptr);
        REQUIRE(server.start());
        const std::unique_ptr<httplib::Client> idle = makeIdleClient(server.get_port());
        REQUIRE(idle != nullptr);
        const request_outcome status = post(server.get_port(), "/status", VALID_STATUS, CLIENT_TIMEOUT);
        REQUIRE(status.answered);
        REQUIRE(status.elapsed < std::chrono::milliseconds(500));
    }
    // one thread and no keep-alive: the connection of the first client was closed after its request
    {
        StatusServer server(makeConfig(1, 1, NO_KEEP_ALIVE), nullptr);
        REQUIRE(server.start());
        const std::unique_ptr<httplib::Client> idle = makeIdleClient(server.get_port());
        REQUIRE(idle != nullptr);
        const request_outcome status = post(server.get_port(), "/status", VALID_STATUS, CLIENT_TIMEOUT);
        REQUIRE(status.answered);
        REQUIRE(status.elapsed < std::chrono::milliseconds(500));
    }
}

// ---- experiment: how many threads the status of the collector needs to get through --------
//
// the collector posts one status and gives up after 3 s. what stands in its way: clients that
// keep a connection open (a dashboard, a browser) and commands waiting for the broker. each
// holds one thread. the table shows, per number of threads, whether the status still arrives.
TEST_CASE("StatusServer experiment: threads against idle clients and blocked commands", "[.][experiment]") {
    constexpr std::chrono::milliseconds CLIENT_TIMEOUT(3000);  // response limit of the collector
    constexpr std::chrono::milliseconds BROKER_DELAY(3000);    // worst wait for the broker
    constexpr size_t WAITING = 4;
    const std::vector<std::chrono::seconds> keepAliveTimes = {std::chrono::seconds(5), std::chrono::seconds(2)};
    const std::vector<size_t> workerCounts = {2, 3, 4, 6, 8};
    const std::vector<int> idleCounts = {0, 1, 2, 4};
    const std::vector<int> commandCounts = {0, 1, 2};

    std::printf("keep_alive_s,workers,idle_clients,commands,held,status,elapsed_ms\n");
    for (const std::chrono::seconds keepAlive : keepAliveTimes) {
        for (const size_t workers : workerCounts) {
            for (const int idleClients : idleCounts) {
                for (const int commands : commandCounts) {
                    const std::shared_ptr<SlowPublisher> publisher = std::make_shared<SlowPublisher>(BROKER_DELAY);
                    StatusServer server(makeConfig(workers, WAITING, keepAlive), publisher);
                    REQUIRE(server.start());
                    const int port = server.get_port();

                    std::vector<std::unique_ptr<httplib::Client>> idle;
                    for (int index = 0; index < idleClients; ++index) {
                        idle.push_back(makeIdleClient(port));
                    }
                    std::vector<std::thread> holders;
                    for (int index = 0; index < commands; ++index) {
                        holders.emplace_back([port]() {
                            post(port, "/control", STOP_COMMAND, std::chrono::seconds(15));
                        });
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));

                    const request_outcome status = post(port, "/status", VALID_STATUS, CLIENT_TIMEOUT);
                    joinAll(holders);
                    const char* result =
                        status.answered && status.status == 200
                            ? "ok"
                            : (status.elapsed.count() < CLIENT_TIMEOUT.count() - 200 ? "refused" : "timeout");
                    std::printf("%lld,%zu,%d,%d,%d,%s,%lld\n", static_cast<long long>(keepAlive.count()), workers,
                                idleClients, commands, idleClients + commands, result,
                                static_cast<long long>(status.elapsed.count()));
                    std::fflush(stdout);
                }
            }
        }
    }
}

// ---- experiment: which limits fit the load of this system ---------------------------------
//
// load: the collector posts one status per 20 s and gives up after 3 s. POST /control holds a
// thread while the broker acknowledges, 3 s at the worst. on top of that a burst of status
// requests arrives while the commands are in flight: far more than this system produces, to
// see where each setting gives way.
TEST_CASE("StatusServer experiment: threads and waiting places under blocked commands", "[.][experiment]") {
    constexpr std::chrono::milliseconds CLIENT_TIMEOUT(3000);  // response limit of the collector
    constexpr int BURST = 8;
    const std::vector<std::chrono::milliseconds> brokerDelays = {std::chrono::milliseconds(1000),
                                                                 std::chrono::milliseconds(3000)};
    const std::vector<size_t> workerCounts = {1, 2, 4, 8};
    const std::vector<size_t> waitingCounts = {1, 4, 10, 64};
    const std::vector<int> commandCounts = {1, 3};

    std::printf("broker_ms,commands,workers,waiting,ok,refused_at_once,timed_out,worst_ok_ms,worst_refused_ms\n");
    for (const std::chrono::milliseconds brokerDelay : brokerDelays) {
        for (const int commands : commandCounts) {
            for (const size_t workers : workerCounts) {
                for (const size_t waiting : waitingCounts) {
                    const std::shared_ptr<SlowPublisher> publisher = std::make_shared<SlowPublisher>(brokerDelay);
                    StatusServer server(makeConfig(workers, waiting, DEFAULT_KEEP_ALIVE), publisher);
                    REQUIRE(server.start());
                    const int port = server.get_port();

                    // commands beyond the threads wait in line themselves and count as held
                    std::vector<std::thread> holders;
                    for (int index = 0; index < commands; ++index) {
                        holders.emplace_back([port, brokerDelay]() {
                            post(port, "/control", STOP_COMMAND, brokerDelay + std::chrono::seconds(10));
                        });
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));

                    const std::chrono::milliseconds burstTimeout = CLIENT_TIMEOUT;
                    std::vector<request_outcome> outcomes(BURST);
                    std::vector<std::thread> senders;
                    for (int index = 0; index < BURST; ++index) {
                        senders.emplace_back([port, index, &outcomes, burstTimeout]() {
                            outcomes[static_cast<size_t>(index)] = post(port, "/status", VALID_STATUS, burstTimeout);
                        });
                    }
                    joinAll(senders);
                    joinAll(holders);

                    int ok = 0;
                    int refused = 0;
                    int timedOut = 0;
                    long long worstOk = 0;
                    long long worstRefused = 0;
                    for (const request_outcome& outcome : outcomes) {
                        const long long elapsed = outcome.elapsed.count();
                        if (outcome.answered && outcome.status == 200) {
                            ok += 1;
                            worstOk = elapsed > worstOk ? elapsed : worstOk;
                        } else if (elapsed < CLIENT_TIMEOUT.count() - 200) {
                            refused += 1;
                            worstRefused = elapsed > worstRefused ? elapsed : worstRefused;
                        } else {
                            timedOut += 1;
                        }
                    }
                    std::printf("%lld,%d,%zu,%zu,%d,%d,%d,%lld,%lld\n", static_cast<long long>(brokerDelay.count()),
                                commands, workers, waiting, ok, refused, timedOut, worstOk, worstRefused);
                    std::fflush(stdout);
                }
            }
        }
    }
}
