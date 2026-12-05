#pragma once

#include <cstddef>

#include <chrono>
#include <memory>
#include <string>

#include "server/IControlPublisher.h"
#include "server/IStatusHistory.h"

struct status_server_config {
    std::string bindAddress = "0.0.0.0";
    int port = 8080;  // user decision 2026-11-29. 0 lets the system choose, for tests
    // the three values below come from the experiment in docs/experiments (2026-11-29).
    // connections served at the same time. one thread serves one connection: two clients that
    // keep a connection open, one command waiting for the broker, and the status of the collector
    size_t workerThreads = 4;
    // accepted connections that may wait for a free thread. one over this is closed at once
    size_t maxWaitingConnections = 10;
    // a client may keep its connection open between requests (user decision 2026-11-29). while it
    // does, it holds one thread, for at most this long without a request. shorter than the 3 s the
    // collector waits for an answer, so that a status that had to wait for a thread still arrives
    std::chrono::seconds keepAliveTimeout{2};
    // certificate and private key in PEM form. both given: the server speaks HTTPS. both empty: HTTP
    std::string tlsCertFile;
    std::string tlsKeyFile;
};

/**
 * @brief the status server of assignment 3.6
 *
 * POST /status   stores the status of the collector        200, 400
 * GET  /status   hands out the latest status it received   200, 404
 * POST /control  checks a command and publishes it         200, 400, 503
 *
 * the HTTP library gives every connection a worker thread of its own until the connection
 * closes. a request body
 * over the size limit is refused by the library before a handler sees
 * it (P3), and a connection that finds every
 * thread and every waiting place taken is closed at
 * once (P5): the collector then counts a failed send and tries
 * again later.
 *
 * start(), stop() and get_port() belong to one controlling thread
 */
class StatusServer {
public:
    /**
     * @param publisher may be null: POST /control then answers 503
     * @param history may be null: GET /status/history then answers 503 and nothing is recorded
     */
    StatusServer(const status_server_config& config, std::shared_ptr<IControlPublisher> publisher,
                 std::shared_ptr<IStatusHistory> history = nullptr);
    ~StatusServer();

    StatusServer(const StatusServer&) = delete;
    StatusServer& operator=(const StatusServer&) = delete;

    /**
     * @return false when the address could not be bound. the reason is logged
     */
    bool start();

    void stop();

    /**
     * @return the port the server listens on, 0 before start()
     */
    int get_port() const;

private:
    struct impl;
    std::unique_ptr<impl> _impl;
};
