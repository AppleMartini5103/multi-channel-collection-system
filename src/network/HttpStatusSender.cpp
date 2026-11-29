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
    const std::string origin = std::string(_config.server.tls ? "https://" : "http://") + _config.server.host + ":" +
                               std::to_string(_config.server.port);
    httplib::Client client(origin);
    if (_config.server.tls) {
        client.set_ca_cert_path(_config.caFile);
        client.enable_server_certificate_verification(true);
        client.enable_server_hostname_verification(true);
    }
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
