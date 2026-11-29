#pragma once

#include <memory>
#include <string>

#include "server/IControlPublisher.h"

struct status_server_config {
    std::string bindAddress = "0.0.0.0";
    int port = 8080;  // user decision 2026-11-29. 0 lets the system choose, for tests
};

/**
 * @brief the status server of assignment 3.6
 *
 * POST /status   stores the status of the collector        200, 400
 * GET  /status   hands out the latest status it received   200, 404
 * POST /control  checks a command and publishes it         200, 400, 503
 *
 * requests are served by the worker threads of the HTTP library. a request body over the
 * size limit is refused by the library before a handler sees it (P3), and requests over the
 * waiting limit are turned away (P5).
 *
 * start(), stop() and get_port() belong to one controlling thread
 */
class StatusServer {
public:
    /**
     * @param publisher may be null: POST /control then answers 503
     */
    StatusServer(const status_server_config& config, std::shared_ptr<IControlPublisher> publisher);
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
