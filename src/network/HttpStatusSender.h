#pragma once

#include <chrono>
#include <string>

#include "network/IStatusSender.h"
#include "network/ServerUrl.h"

struct http_status_sender_config {
    server_address server;
    std::chrono::milliseconds connectTimeout{0};
    std::chrono::milliseconds readTimeout{0};  // also the limit for writing the request
    // CA certificate the server is verified against. used when the address is https
    std::string caFile;
};

/**
 * @brief sends the status with HTTP POST /status (assignment 3.4)
 *
 * every send opens its own connection: one request per reporting period does not justify
 * keeping one open, and a server that came back is reached again without any extra state.
 * with an https address the certificate of the server is verified against the CA file and its
 * name against the host
 * of the address; a server that fails either is not sent to.
 * send() blocks up to the connect timeout plus the read
 * timeout
 */
class HttpStatusSender : public IStatusSender {
public:
    explicit HttpStatusSender(const http_status_sender_config& config);

    const char* get_name() const override;
    send_result send(const std::string& body) override;

private:
    http_status_sender_config _config;
};
