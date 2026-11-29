#include "server/StatusServer.h"

#include <cstddef>

#include <chrono>
#include <exception>
#include <thread>
#include <utility>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "protocol/ControlCommand.h"
#include "protocol/StatusJson.h"
#include "server/StatusStore.h"
#include "util/log/Logger.h"
#include "util/time/TimeText.h"

namespace {

constexpr const char* STATUS_PATH = "/status";
constexpr const char* CONTROL_PATH = "/control";
constexpr const char* JSON_CONTENT_TYPE = "application/json";

constexpr int HTTP_OK = 200;
constexpr int HTTP_BAD_REQUEST = 400;
constexpr int HTTP_NOT_FOUND = 404;
constexpr int HTTP_INTERNAL_ERROR = 500;
constexpr int HTTP_UNAVAILABLE = 503;

// a bound chosen by the implementation: a status is under 1 KiB
constexpr size_t MAX_BODY_BYTES = static_cast<size_t>(64) * 1024;

std::string errorBody(const std::string& reason) {
    nlohmann::ordered_json document;
    document["error"] = reason;
    return document.dump();
}

std::string resultBody(const char* result) {
    nlohmann::ordered_json document;
    document["result"] = result;
    return document.dump();
}

}  // namespace

struct StatusServer::impl {
    status_server_config config;
    std::shared_ptr<IControlPublisher> publisher;
    std::unique_ptr<httplib::Server> serverOwner;
    httplib::Server& server;
    StatusStore store;
    std::thread thread;
    int port = 0;

    void addRoutes();

    explicit impl(std::unique_ptr<httplib::Server> made)
        : serverOwner(std::move(made))
        , server(*serverOwner) {
    }
};

void StatusServer::impl::addRoutes() {
    server.Post(STATUS_PATH, [this](const httplib::Request& request, httplib::Response& response) {
        const status_parse_result parsed = parseStatusJson(request.body);
        if (!parsed.status.has_value()) {
            LOG_WARN(server, rx, "status refused reason={} bytes={}", parsed.error, request.body.size());
            response.status = HTTP_BAD_REQUEST;
            response.set_content(errorBody(parsed.error), JSON_CONTENT_TYPE);
            return;
        }
        store.put(*parsed.status, formatMilliTime(std::chrono::system_clock::now()));
        LOG_INFO(server, rx, "status stored collector_id={} state={} max_offset_ms={:.2f} locked={}",
                 parsed.status->collectorId, toText(parsed.status->state), parsed.status->maxOffsetMs,
                 parsed.status->locked);
        response.status = HTTP_OK;
        response.set_content(resultBody("ok"), JSON_CONTENT_TYPE);
    });

    server.Get(STATUS_PATH, [this](const httplib::Request&, httplib::Response& response) {
        const std::optional<stored_status> latest = store.get_latest();
        if (!latest.has_value()) {
            response.status = HTTP_NOT_FOUND;
            response.set_content(errorBody("no status yet"), JSON_CONTENT_TYPE);
            return;
        }
        response.status = HTTP_OK;
        response.set_content(toStatusJson(latest->status, latest->receivedAt), JSON_CONTENT_TYPE);
    });

    server.Post(CONTROL_PATH, [this](const httplib::Request& request, httplib::Response& response) {
        const control_parse_result parsed = parseControlCommand(request.body);
        if (!parsed.command.has_value()) {
            LOG_WARN(server, cmd, "command refused reason={} bytes={}", parsed.error, request.body.size());
            response.status = HTTP_BAD_REQUEST;
            response.set_content(errorBody(parsed.error), JSON_CONTENT_TYPE);
            return;
        }
        const std::string payload = toControlJson(*parsed.command);
        if (publisher == nullptr || !publisher->publish(payload)) {
            LOG_WARN(server, cmd, "command not published reason=broker_unavailable payload={}", payload);
            response.status = HTTP_UNAVAILABLE;
            response.set_content(errorBody("broker unavailable"), JSON_CONTENT_TYPE);
            return;
        }
        LOG_INFO(server, cmd, "command published payload={}", payload);
        response.status = HTTP_OK;
        response.set_content(resultBody("published"), JSON_CONTENT_TYPE);
    });

    server.set_exception_handler([](const httplib::Request&, httplib::Response& response, std::exception_ptr error) {
        std::string reason = "unknown";
        try {
            std::rethrow_exception(std::move(error));
        } catch (const std::exception& caught) {
            reason = caught.what();
        } catch (...) {
            reason = "not a std::exception";
        }
        LOG_ERROR(server, sys, "request failed reason={}", reason);
        response.status = HTTP_INTERNAL_ERROR;
        response.set_content(errorBody("internal error"), JSON_CONTENT_TYPE);
    });
}

namespace {

// HTTPS when a certificate and a key are named, HTTP otherwise
std::unique_ptr<httplib::Server> makeHttpServer(const status_server_config& config) {
    if (!config.tlsCertFile.empty() || !config.tlsKeyFile.empty()) {
        return std::make_unique<httplib::SSLServer>(config.tlsCertFile.c_str(), config.tlsKeyFile.c_str());
    }
    return std::make_unique<httplib::Server>();
}

}  // namespace

StatusServer::StatusServer(const status_server_config& config, std::shared_ptr<IControlPublisher> publisher)
    : _impl(std::make_unique<impl>(makeHttpServer(config))) {
    _impl->config = config;
    _impl->publisher = std::move(publisher);
    _impl->server.set_payload_max_length(MAX_BODY_BYTES);
    // zero would mean "no limit" to the library: at least one thread and one waiting place
    const size_t workers = config.workerThreads > 0 ? config.workerThreads : 1;
    const size_t waiting = config.maxWaitingConnections > 0 ? config.maxWaitingConnections : 1;
    _impl->server.new_task_queue = [workers, waiting]() {
        return new httplib::ThreadPool(workers, workers, waiting);
    };
    if (config.keepAliveTimeout.count() > 0) {
        _impl->server.set_keep_alive_timeout(static_cast<time_t>(config.keepAliveTimeout.count()));
    } else {
        // no keep-alive: the connection is closed after every request
        _impl->server.set_keep_alive_max_count(1);
    }
    _impl->addRoutes();
}

StatusServer::~StatusServer() {
    stop();
}

bool StatusServer::start() {
    if (_impl->thread.joinable()) {
        return false;
    }
    // an HTTPS server whose certificate or key could not be loaded is not valid
    if (!_impl->server.is_valid()) {
        LOG_ERROR(server, cfg, "start refused reason=bad_certificate_or_key cert={} key={}", _impl->config.tlsCertFile,
                  _impl->config.tlsKeyFile);
        return false;
    }
    if (_impl->config.port == 0) {
        _impl->port = _impl->server.bind_to_any_port(_impl->config.bindAddress);
        if (_impl->port <= 0) {
            LOG_ERROR(server, net, "bind failed address={} port=any", _impl->config.bindAddress);
            _impl->port = 0;
            return false;
        }
    } else {
        if (!_impl->server.bind_to_port(_impl->config.bindAddress, _impl->config.port)) {
            LOG_ERROR(server, net, "bind failed address={} port={}", _impl->config.bindAddress, _impl->config.port);
            return false;
        }
        _impl->port = _impl->config.port;
    }
    _impl->thread = std::thread([this]() {
        if (!_impl->server.listen_after_bind()) {
            LOG_ERROR(server, net, "listen ended with an error port={}", _impl->port);
        }
    });
    _impl->server.wait_until_ready();
    LOG_INFO(server, life, "listening address={} port={} tls={}", _impl->config.bindAddress, _impl->port,
             !_impl->config.tlsCertFile.empty());
    return true;
}

void StatusServer::stop() {
    if (!_impl->thread.joinable()) {
        return;
    }
    _impl->server.stop();
    _impl->thread.join();
    LOG_INFO(server, life, "stopped port={}", _impl->port);
}

int StatusServer::get_port() const {
    return _impl->port;
}
