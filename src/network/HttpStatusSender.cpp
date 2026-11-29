#include "network/HttpStatusSender.h"

#include <httplib.h>

namespace {

constexpr const char* STATUS_PATH = "/status";  // assignment 3.6
constexpr const char* JSON_CONTENT_TYPE = "application/json";
constexpr int HTTP_OK = 200;

}  // namespace

HttpStatusSender::HttpStatusSender(const http_status_sender_config& config)
    : _config(config) {
}

const char* HttpStatusSender::get_name() const {
    return "http_status_sender";
}

send_result HttpStatusSender::send(const std::string& body) {
    send_result result;
    httplib::Client client(_config.server.host, _config.server.port);
    client.set_connection_timeout(_config.connectTimeout);
    client.set_read_timeout(_config.readTimeout);
    client.set_write_timeout(_config.readTimeout);

    const httplib::Result response = client.Post(STATUS_PATH, body, JSON_CONTENT_TYPE);
    if (!response) {
        result.error = httplib::to_string(response.error());
        return result;
    }
    if (response->status != HTTP_OK) {
        result.error = "http status " + std::to_string(response->status);
        return result;
    }
    result.ok = true;
    return result;
}
