#pragma once

#include <optional>
#include <string>

struct server_address {
    std::string host;
    int port = 80;
};

/**
 * @brief reads "http://host[:port]" with an optional trailing slash
 *
 * the text comes from a configuration file, so nothing else is accepted (P3): no other scheme,
 * no path, no user part, a port between 1 and 65535, a host of letters, digits, '.' and '-'
 * @return nothing when the text is not such an address
 */
std::optional<server_address> parseServerUrl(const std::string& url);
