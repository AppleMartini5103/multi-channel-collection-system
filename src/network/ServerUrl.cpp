#include "network/ServerUrl.h"

namespace {

constexpr const char* HTTP_SCHEME = "http://";
constexpr const char* HTTPS_SCHEME = "https://";
constexpr const char* MQTT_SCHEME = "tcp://";
constexpr const char* MQTTS_SCHEME = "ssl://";
constexpr int DEFAULT_HTTP_PORT = 80;
constexpr int DEFAULT_HTTPS_PORT = 443;
constexpr int DEFAULT_MQTT_PORT = 1883;
constexpr int DEFAULT_MQTTS_PORT = 8883;
constexpr size_t MAX_HOST_LENGTH = 253;  // longest DNS name
constexpr size_t MAX_PORT_DIGITS = 5;
constexpr int MAX_PORT = 65535;
constexpr int DECIMAL_BASE = 10;
constexpr char FIRST_VISIBLE_CHARACTER = '!';
constexpr char LAST_VISIBLE_CHARACTER = '~';
constexpr const char* RTSP_SCHEME = "rtsp://";

bool isHostCharacter(char character) {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '.' || character == '-';
}

std::optional<server_address> parseAddress(const std::string& url, const std::string& scheme, int defaultPort) {
    if (url.compare(0, scheme.size(), scheme) != 0) {
        return std::nullopt;
    }
    std::string rest = url.substr(scheme.size());
    if (!rest.empty() && rest.back() == '/') {
        rest.pop_back();
    }

    server_address address;
    address.port = defaultPort;
    const size_t colon = rest.find(':');
    address.host = rest.substr(0, colon);
    if (address.host.empty() || address.host.size() > MAX_HOST_LENGTH) {
        return std::nullopt;
    }
    for (const char character : address.host) {
        if (!isHostCharacter(character)) {
            return std::nullopt;
        }
    }
    if (colon == std::string::npos) {
        return address;
    }

    const std::string portText = rest.substr(colon + 1);
    if (portText.empty() || portText.size() > MAX_PORT_DIGITS) {
        return std::nullopt;
    }
    int port = 0;
    for (const char character : portText) {
        if (character < '0' || character > '9') {
            return std::nullopt;
        }
        port = port * DECIMAL_BASE + (character - '0');
    }
    if (port < 1 || port > MAX_PORT) {
        return std::nullopt;
    }
    address.port = port;
    return address;
}

// the plain form first, then the encrypted one
std::optional<server_address> parseEither(const std::string& url, const char* plainScheme, int plainPort,
                                          const char* tlsScheme, int tlsPort) {
    std::optional<server_address> address = parseAddress(url, plainScheme, plainPort);
    if (address.has_value()) {
        return address;
    }
    address = parseAddress(url, tlsScheme, tlsPort);
    if (address.has_value()) {
        address->tls = true;
    }
    return address;
}

}  // namespace

std::optional<server_address> parseServerUrl(const std::string& url) {
    return parseEither(url, HTTP_SCHEME, DEFAULT_HTTP_PORT, HTTPS_SCHEME, DEFAULT_HTTPS_PORT);
}

std::optional<server_address> parseBrokerUrl(const std::string& url) {
    return parseEither(url, MQTT_SCHEME, DEFAULT_MQTT_PORT, MQTTS_SCHEME, DEFAULT_MQTTS_PORT);
}

bool isValidMqttTopic(const std::string& topic) {
    if (topic.empty() || topic.size() > MAX_MQTT_TOPIC_LENGTH) {
        return false;
    }
    for (const char character : topic) {
        if (character < FIRST_VISIBLE_CHARACTER || character > LAST_VISIBLE_CHARACTER || character == '#' ||
            character == '+') {
            return false;
        }
    }
    return true;
}

bool isValidStreamUrl(const std::string& url) {
    if (url.size() > MAX_STREAM_URL_LENGTH) {
        return false;
    }
    for (const std::string& scheme : {std::string(RTSP_SCHEME), std::string(HTTP_SCHEME)}) {
        if (url.compare(0, scheme.size(), scheme) != 0) {
            continue;
        }
        if (url.size() == scheme.size()) {
            return false;
        }
        for (const char character : url) {
            if (character < FIRST_VISIBLE_CHARACTER || character > LAST_VISIBLE_CHARACTER) {
                return false;
            }
        }
        return true;
    }
    return false;
}
