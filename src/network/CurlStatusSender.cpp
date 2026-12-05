#include "network/CurlStatusSender.h"

#include <cstddef>

#include <limits>
#include <memory>
#include <mutex>

#include <curl/curl.h>

namespace {

constexpr const char* STATUS_PATH = "/status";  // assignment 3.6
constexpr const char* JSON_HEADER = "Content-Type: application/json";
constexpr long HTTP_OK = 200;

// libcurl is set up once for the process, before the first handle
void initializeCurl() {
    static std::once_flag once;
    std::call_once(once, []() {
        curl_global_init(CURL_GLOBAL_DEFAULT);
    });
}

// the answer is not used beyond its status code: every byte is taken and dropped, none is kept
size_t discardAnswer(char*, size_t size, size_t count, void*) {
    return size * count;
}

struct handle_closer {
    void operator()(CURL* handle) const {
        curl_easy_cleanup(handle);
    }
};

struct header_closer {
    void operator()(curl_slist* headers) const {
        curl_slist_free_all(headers);
    }
};

long toMilliseconds(std::chrono::milliseconds span) {
    const int64_t most = static_cast<int64_t>(std::numeric_limits<long>::max());
    const int64_t count = static_cast<int64_t>(span.count());
    return static_cast<long>(count < 1 ? 1 : (count > most ? most : count));
}

}  // namespace

CurlStatusSender::CurlStatusSender(const http_status_sender_config& config)
    : _config(config) {
    initializeCurl();
}

const char* CurlStatusSender::get_name() const {
    return "curl_status_sender";
}

send_result CurlStatusSender::send(const std::string& body) {
    send_result result;
    if (body.size() > static_cast<size_t>(std::numeric_limits<long>::max())) {
        result.error = "body too large";
        return result;
    }
    const std::unique_ptr<CURL, handle_closer> handle(curl_easy_init());
    const std::unique_ptr<curl_slist, header_closer> headers(curl_slist_append(nullptr, JSON_HEADER));
    if (handle == nullptr || headers == nullptr) {
        result.error = "out of memory";
        return result;
    }
    const std::string url = std::string(_config.server.tls ? "https://" : "http://") + _config.server.host + ":" +
                            std::to_string(_config.server.port) + STATUS_PATH;
    char errorText[CURL_ERROR_SIZE] = {0};

    curl_easy_setopt(handle.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(handle.get(), CURLOPT_HTTPHEADER, headers.get());
    // the length is given: the body may hold any byte
    curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDS, body.data());
    curl_easy_setopt(handle.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    curl_easy_setopt(handle.get(), CURLOPT_WRITEFUNCTION, discardAnswer);
    curl_easy_setopt(handle.get(), CURLOPT_ERRORBUFFER, errorText);
    // the whole transfer, the connect included, ends within the two timeouts of the settings
    curl_easy_setopt(handle.get(), CURLOPT_CONNECTTIMEOUT_MS, toMilliseconds(_config.connectTimeout));
    curl_easy_setopt(handle.get(), CURLOPT_TIMEOUT_MS, toMilliseconds(_config.connectTimeout + _config.readTimeout));
    // no signals: this runs on a thread of a multi-threaded program
    curl_easy_setopt(handle.get(), CURLOPT_NOSIGNAL, 1L);
    // only the server of the settings: no proxy of the environment, no redirect, no other protocol
    curl_easy_setopt(handle.get(), CURLOPT_PROXY, "");
    curl_easy_setopt(handle.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(handle.get(), CURLOPT_PROTOCOLS_STR, _config.server.tls ? "https" : "http");
    // every send is a connection of its own, as with the other sender
    curl_easy_setopt(handle.get(), CURLOPT_FORBID_REUSE, 1L);
    if (_config.server.tls) {
        curl_easy_setopt(handle.get(), CURLOPT_CAINFO, _config.caFile.c_str());
        curl_easy_setopt(handle.get(), CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(handle.get(), CURLOPT_SSL_VERIFYHOST, 2L);
    }

    const CURLcode code = curl_easy_perform(handle.get());
    if (code != CURLE_OK) {
        result.error = errorText[0] != '\0' ? std::string(errorText) : std::string(curl_easy_strerror(code));
        return result;
    }
    long status = 0;
    curl_easy_getinfo(handle.get(), CURLINFO_RESPONSE_CODE, &status);
    if (status != HTTP_OK) {
        result.error = "http status " + std::to_string(status);
        return result;
    }
    result.ok = true;
    return result;
}
