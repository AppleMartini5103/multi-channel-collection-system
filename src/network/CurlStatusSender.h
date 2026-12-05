#pragma once

#include <string>

#include "network/HttpStatusSender.h"
#include "network/IStatusSender.h"

/**
 * @brief sends the status with HTTP POST /status through libcurl (user decision 2026-12-06)
 *
 * the same contract as HttpStatusSender, with another HTTP library underneath: every send opens
 * its own connection, an https address is verified against the CA file and the host of the
 * address, anything but 200 is a failure, and send() blocks at most the connect timeout plus the
 * read timeout. chosen by the setting status.http_client
 */
class CurlStatusSender : public IStatusSender {
public:
    explicit CurlStatusSender(const http_status_sender_config& config);

    const char* get_name() const override;
    send_result send(const std::string& body) override;

private:
    http_status_sender_config _config;
};
