#include "server/StatusServer.h"

#include <cstddef>
#include <cstdint>

#include <chrono>
#include <exception>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "protocol/ControlCommand.h"
#include "protocol/StatusJson.h"
#include "server/StatusStore.h"
#include "util/log/Logger.h"
#include "util/time/TimeText.h"

namespace {

constexpr const char* STATUS_PATH = "/status";
constexpr const char* HISTORY_PATH = "/status/history";
constexpr const char* CONTROL_PATH = "/control";
constexpr const char* LIMIT_PARAMETER = "limit";
constexpr const char* FROM_PARAMETER = "from";
constexpr const char* TO_PARAMETER = "to";
constexpr const char* BEFORE_PARAMETER = "before";
constexpr const char* JSON_CONTENT_TYPE = "application/json";

constexpr int HTTP_OK = 200;
constexpr int HTTP_BAD_REQUEST = 400;
constexpr int HTTP_NOT_FOUND = 404;
constexpr int HTTP_INTERNAL_ERROR = 500;
constexpr int HTTP_UNAVAILABLE = 503;

// a bound chosen by the implementation: a status is under 1 KiB
constexpr size_t MAX_BODY_BYTES = static_cast<size_t>(64) * 1024;

// statuses handed out by one GET /status/history: without a limit, and at most. chosen by the
// implementation. the size and the time of the largest answer are in docs/experiments, section 14
constexpr size_t DEFAULT_HISTORY_LIMIT = 20;
constexpr size_t MAX_HISTORY_LIMIT = 1000;
// digits of MAX_HISTORY_LIMIT: a longer text cannot be a valid limit and is not converted at all
constexpr size_t MAX_LIMIT_DIGITS = 4;
constexpr size_t DECIMAL_BASE = 10;

// the notation of received_at, the only one a time of a history request may have (user decision
// 2026-12-31). a digit stands for a digit, every other letter for itself
constexpr std::string_view HISTORY_TIME_SHAPE = "0000-00-00 00:00:00.000";
constexpr size_t MONTH_OFFSET = 5;
constexpr size_t DAY_OFFSET = 8;
constexpr size_t HOUR_OFFSET = 11;
constexpr size_t MINUTE_OFFSET = 14;
constexpr size_t SECOND_OFFSET = 17;
constexpr int MAX_MONTH = 12;
constexpr int MAX_DAY = 31;
constexpr int MAX_HOUR = 23;
constexpr int MAX_MINUTE = 59;
constexpr int MAX_SECOND = 59;

// two digits of a text already known to hold digits there
int twoDigits(const std::string& text, size_t offset) {
    return (text[offset] - '0') * static_cast<int>(DECIMAL_BASE) + (text[offset + 1] - '0');
}

// a time of a history request. the text comes from the network (P3): the length is checked first,
// then every letter, then the ranges. the day is not checked against the month: such a time
// simply matches no record
bool isHistoryTime(const std::string& text) {
    if (text.size() != HISTORY_TIME_SHAPE.size()) {
        return false;
    }
    for (size_t index = 0; index < text.size(); ++index) {
        const bool digitWanted = HISTORY_TIME_SHAPE[index] == '0';
        const bool digit = text[index] >= '0' && text[index] <= '9';
        if (digitWanted ? !digit : text[index] != HISTORY_TIME_SHAPE[index]) {
            return false;
        }
    }
    const int month = twoDigits(text, MONTH_OFFSET);
    const int day = twoDigits(text, DAY_OFFSET);
    return month >= 1 && month <= MAX_MONTH && day >= 1 && day <= MAX_DAY && twoDigits(text, HOUR_OFFSET) <= MAX_HOUR &&
           twoDigits(text, MINUTE_OFFSET) <= MAX_MINUTE && twoDigits(text, SECOND_OFFSET) <= MAX_SECOND;
}

// the limit of a history request: digits only, 1 to MAX_HISTORY_LIMIT. the text comes from the
// network (P3)
std::optional<size_t> parseHistoryLimit(const std::string& text) {
    if (text.empty() || text.size() > MAX_LIMIT_DIGITS) {
        return std::nullopt;
    }
    size_t value = 0;
    for (const char letter : text) {
        if (letter < '0' || letter > '9') {
            return std::nullopt;
        }
        value = value * DECIMAL_BASE + static_cast<size_t>(letter - '0');
    }
    if (value < 1 || value > MAX_HISTORY_LIMIT) {
        return std::nullopt;
    }
    return value;
}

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
    std::shared_ptr<IStatusHistory> history;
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
        const std::string receivedAt = formatMilliTime(std::chrono::system_clock::now());
        store.put(*parsed.status, receivedAt);
        if (history != nullptr) {
            history_record record;
            record.receivedAt = receivedAt;
            record.collectorId = parsed.status->collectorId;
            record.body = toStatusJson(*parsed.status, receivedAt);
            if (!history->add(record)) {
                // the latest status is kept; the sender learns that the history has a gap (P4)
                LOG_ERROR(server, rx, "status not recorded collector_id={}", parsed.status->collectorId);
                response.status = HTTP_INTERNAL_ERROR;
                response.set_content(errorBody("history write failed"), JSON_CONTENT_TYPE);
                return;
            }
        }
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

    server.Get(HISTORY_PATH, [this](const httplib::Request& request, httplib::Response& response) {
        if (history == nullptr) {
            response.status = HTTP_UNAVAILABLE;
            response.set_content(errorBody("history is not enabled"), JSON_CONTENT_TYPE);
            return;
        }
        size_t limit = DEFAULT_HISTORY_LIMIT;
        if (request.has_param(LIMIT_PARAMETER)) {
            const std::optional<size_t> asked = parseHistoryLimit(request.get_param_value(LIMIT_PARAMETER));
            if (!asked.has_value()) {
                response.status = HTTP_BAD_REQUEST;
                response.set_content(errorBody("limit must be between 1 and 1000"), JSON_CONTENT_TYPE);
                return;
            }
            limit = *asked;
        }
        history_range range;
        if (request.has_param(FROM_PARAMETER)) {
            range.from = request.get_param_value(FROM_PARAMETER);
            if (!isHistoryTime(range.from)) {
                response.status = HTTP_BAD_REQUEST;
                response.set_content(errorBody("from must be YYYY-MM-DD HH:MM:SS.mmm"), JSON_CONTENT_TYPE);
                return;
            }
        }
        if (request.has_param(TO_PARAMETER)) {
            range.to = request.get_param_value(TO_PARAMETER);
            if (!isHistoryTime(range.to)) {
                response.status = HTTP_BAD_REQUEST;
                response.set_content(errorBody("to must be YYYY-MM-DD HH:MM:SS.mmm"), JSON_CONTENT_TYPE);
                return;
            }
        }
        // the notation has a fixed width, so the order of the texts is the order of the times
        if (!range.from.empty() && !range.to.empty() && range.from > range.to) {
            response.status = HTTP_BAD_REQUEST;
            response.set_content(errorBody("from must not be later than to"), JSON_CONTENT_TYPE);
            return;
        }
        const std::optional<std::vector<history_record>> records = history->get_between(range, limit);
        nlohmann::ordered_json statuses = nlohmann::ordered_json::array();
        bool readable = records.has_value();
        if (readable) {
            for (const history_record& record : *records) {
                // the server wrote this text itself; a row that does not parse means a damaged file
                nlohmann::ordered_json status = nlohmann::ordered_json::parse(record.body, nullptr, false);
                if (status.is_discarded()) {
                    readable = false;
                    break;
                }
                statuses.push_back(std::move(status));
            }
        }
        if (!readable) {
            LOG_ERROR(server, sys, "history not handed out limit={}", limit);
            response.status = HTTP_INTERNAL_ERROR;
            response.set_content(errorBody("history read failed"), JSON_CONTENT_TYPE);
            return;
        }
        nlohmann::ordered_json document;
        document["count"] = statuses.size();
        document["statuses"] = std::move(statuses);
        response.status = HTTP_OK;
        response.set_content(document.dump(), JSON_CONTENT_TYPE);
    });

    server.Delete(HISTORY_PATH, [this](const httplib::Request& request, httplib::Response& response) {
        if (history == nullptr) {
            response.status = HTTP_UNAVAILABLE;
            response.set_content(errorBody("history is not enabled"), JSON_CONTENT_TYPE);
            return;
        }
        std::string before;
        if (request.has_param(BEFORE_PARAMETER)) {
            before = request.get_param_value(BEFORE_PARAMETER);
            // an empty text would mean "everything" to the history: it is refused like any other
            // text that is not a time
            if (!isHistoryTime(before)) {
                response.status = HTTP_BAD_REQUEST;
                response.set_content(errorBody("before must be YYYY-MM-DD HH:MM:SS.mmm"), JSON_CONTENT_TYPE);
                return;
            }
        }
        const std::optional<uint64_t> removed = history->remove_before(before);
        if (!removed.has_value()) {
            LOG_ERROR(server, sys, "history not deleted before={}", before.empty() ? "all" : before);
            response.status = HTTP_INTERNAL_ERROR;
            response.set_content(errorBody("history delete failed"), JSON_CONTENT_TYPE);
            return;
        }
        // records are gone for good and the server knows no accounts: every deletion is logged
        LOG_WARN(server, cmd, "history deleted rows={} before={}", *removed, before.empty() ? "all" : before);
        nlohmann::ordered_json document;
        document["deleted"] = *removed;
        response.status = HTTP_OK;
        response.set_content(document.dump(), JSON_CONTENT_TYPE);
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

StatusServer::StatusServer(const status_server_config& config, std::shared_ptr<IControlPublisher> publisher,
                           std::shared_ptr<IStatusHistory> history)
    : _impl(std::make_unique<impl>(makeHttpServer(config))) {
    _impl->config = config;
    _impl->publisher = std::move(publisher);
    _impl->history = std::move(history);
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
