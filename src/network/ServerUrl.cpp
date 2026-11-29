#include "network/ServerUrl.h"

#include <cstddef>

namespace {

constexpr const char* SCHEME = "http://";
constexpr size_t SCHEME_LENGTH = 7;
constexpr size_t MAX_HOST_LENGTH = 253;  // longest DNS name
constexpr size_t MAX_PORT_DIGITS = 5;
constexpr int MAX_PORT = 65535;
constexpr int DECIMAL_BASE = 10;

bool isHostCharacter(char character) {
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           (character >= '0' && character <= '9') || character == '.' || character == '-';
}

}  // namespace

std::optional<server_address> parseServerUrl(const std::string& url) {
    if (url.compare(0, SCHEME_LENGTH, SCHEME) != 0) {
        return std::nullopt;
    }
    std::string rest = url.substr(SCHEME_LENGTH);
    if (!rest.empty() && rest.back() == '/') {
        rest.pop_back();
    }

    server_address address;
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
